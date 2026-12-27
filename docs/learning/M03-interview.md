# M03 面试复习资料（审核后）

- **模块**：M03（异步数据库与事务基础）
- **最终 PASS 候选完整哈希**：`c2e0b6581dfc3befd898ae6cf238eacf9bf12aad`（分支 `feat/m03-database`，基线 `4803022aa253d0df1286c9a6d94c97d39aaaccb1`）
- **审核报告**：[M03-r1.md](../review/M03-r1.md)（裁决：`PASS`，0 项确认缺陷）
- **实测范围与限制**：覆盖 MySQL `8.4.13` TLS 连接池有界租借、单连接异步事务状态机（`READ COMMITTED`、回滚、`COMMIT` 结果不明 `UNKNOWN`、取消与 `COM_RESET_CONNECTION` 重置）、独立进程同步迁移器及单线程 `io_context` 池满 `PING -> PONG` 非阻塞验证；不包含业务表、幂等重查闭环、Redis 提示及容量压测。下列讲述稿为**参考材料**，个人实际经历与简历表述须本人复测确认后使用。

## 1　一页速记

- **解决的问题**：在不阻塞 Asio 事件循环的前提下，安全完成 MySQL 8.4 连接租借、单连接原子事务、会话重置、提交结果不明区分以及幂等 DDL 版本迁移。
- **真实设计**：`MySqlRuntime` 用外层 `State::strand` + `connection_executor = {}` 包裹 `connection_pool(thread_safe=true)` 消除 `cancel_at` 竞态，并在 `asio::post` 前以 CAS 预留 `pending` 实现有界排队；`Transaction` 持有单一 `pooled_connection`，按 `isolation -> begin -> statement -> commit` 串行推进，非致命错走独立 `2s` `ROLLBACK`，致命错/取消交池重置或重连，`COMMIT` 后错误明确置 `DbStatus::unknown`，退出时非 `ok` 清空 `results` 并以 `lease_ = {}` 强制重置归还；`migrate()` 独立进程持有 `GET_LOCK` 命名锁、校验前缀账本并强制单语句幂等 DDL。
- **关键 API**：`MySqlRuntime::{async_acquire, stop}`、`Statement::bind`、`async_transaction`、`migrate`。
- **常见坑**：把事务的三条 SQL 分别交给池执行；忘记在 `post` 前限制待租借队列；直接在 `thread_safe=true` 池上裸用 `cancel_at` 引发竞态；把 `operation_aborted` 当普通 SQL 错误在残流上补发 `ROLLBACK`；把 `COMMIT` 断连误判成失败回滚；企图用 `START TRANSACTION` 包裹 MySQL DDL。
- **证据边界**：`debug`/`release`/`asan` 均 M03 `4/4`、全量 `17/17` 退出 `0`；默认 TSan ASLR 报地址映射失败（退出 `8`，0 data race），`setarch x86_64 -R` 下 M03 `4/4`、全量 `17/17` 及独立反例 `CE1`–`CE5`（含回环代理截断 `COMMIT` 响应实证 `UNKNOWN` 与重连）全部退出 `0`。

### 30 秒项目讲述（参考稿，个人经历待确认）

> RelayIM 的 M03 基于 Boost.MySQL 实现了异步数据库与事务底座。`MySqlRuntime` 在 `post` 前用 CAS 限制待租借队列并把池与连接绑定到同一外层 `strand`，防止慢查询卡死 `PING` 心跳和 `cancel_at` 竞态；`Transaction` 独占单租约顺序执行 `READ COMMITTED` 事务，区分“可回滚失败”与“已发起 `COMMIT` 后的 `UNKNOWN`”，归还时强制 `COM_RESET_CONNECTION`；独立进程 `migrate()` 用 `GET_LOCK` 和前缀账本安全管理可重跑的 MySQL DDL。

### 90 秒项目讲述（参考稿，个人经历待确认）

> 为了给后面的账号和消息收件箱同事务写入打底座，M03 没有引入同步驱动和额外 DB 线程池，而是直接基于 Boost.MySQL 的异步 `connection_pool` 封装了三块核心能力。第一是 **`MySqlRuntime` 有界准入与防竞态**：我们在 `asio::post` 前就用原子 CAS 扣减待租借额度，超额直接拒收，避免排队任务本身打爆内存；同时把外层 `State::strand` 传给池并把 `connection_executor` 留空，解决了 Boost.MySQL 文档警告的 `thread_safe` 与 `cancel_at` 并发定时器竞态。第二是 **`Transaction` 单租约状态机**：事务状态绑定在一条物理连接上，因此每笔事务独占一个 `pooled_connection`，显式设 `READ COMMITTED`，非致命错误（如 `1062` 重复键）走独立 `2s` 期限发 `ROLLBACK` 并保留原始错误阶段；遇到传输断连或 `cancel_at` 超时取消时不在残流上补发 `ROLLBACK`，直接通过 `lease_ = {}` 让池重置或重连；特别地，只要 `COMMIT AND NO CHAIN NO RELEASE` 已经发起后返回任何错误，一律标记 `DbStatus::unknown` 且清空结果，绝不误判为回滚，留给上层用业务幂等键仲裁。第三是 **`migrate()` 独立迁移器**：因为 MySQL DDL 会隐式提交、普通事务包不住，我们在专用连接上拿 `GET_LOCK('relayim:' + LEFT(DATABASE(), 56), 5)` 串行多进程，要求单语句与幂等 DDL，并用前缀账本拒绝改名或旧清单访问新库。在独立审核反例中，我们还用回环代理截断真实 `COMMIT` 响应，验证了 `UNKNOWN` 上报、服务端落盘和自动重连。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|连接池复用与事务连接亲和性|事务隔离、`LAST_INSERT_ID`、行锁和未提交状态都归属单条 MySQL 会话| [transaction.cpp](../../src/storage/transaction.cpp#L20-L110) `Transaction::lease_`|三条 SQL 各自向池借连接，可能落到不同物理连接导致无法回滚或锁失配|
|InnoDB 隔离级别与锁定读|`REPEATABLE READ` 默认带间隙锁/临键锁；`READ COMMITTED` 减少不必要间隙锁并使普通读看到最新已提交快照；`SELECT ... FOR UPDATE` 执行当前读并加排他行锁|[transaction.cpp](../../src/storage/transaction.cpp#L29)、[lock_demo.cpp](../../tests/db/lock_demo.cpp)|默认沿用服务器全局 `REPEATABLE READ`，导致后续热点写入与范围查询产生额外锁竞争|
|`COM_RESET_CONNECTION` 与会话卫生|复用连接时，上一租户改过的隔离级别、用户变量 `@var`、临时表和未提交事务会残留|[transaction.cpp](../../src/storage/transaction.cpp#L108) `lease_ = {}`（触发 `should_reset = true`）|盲目调用 `return_without_reset()` 把脏会话或残余事务交给下一个请求|
|提交结果未决（Commit Outcome Unknown）|客户端发出 `COMMIT` 后网络断开，服务端可能已提交也可能未提交，客户端无法单靠断连判断|[transaction.cpp](../../src/storage/transaction.cpp#L46) `TxPhase::commit -> DbStatus::unknown`|把断连一律映射为失败回滚或换新键自动重发，造成消息重复写入|
|Asio `cancel_at` 与半途流污染|`cancel_at` 并行挂起定时器发射取消信号，要求关联执行器处于 strand；中途取消可能使协议帧失步|[mysql_runtime.cpp](../../src/storage/mysql_runtime.cpp#L16-L28)、[transaction.cpp](../../src/storage/transaction.cpp#L47)|在 `thread_safe=true` 裸池上用 `cancel_at` 引发竞态，或在 `operation_aborted` 后继续往同连接发 `ROLLBACK`|
|MySQL 8.4 DDL 隐式提交与 `GET_LOCK`|MySQL DDL 会触发隐式提交，不能被 `START TRANSACTION` 回滚；`GET_LOCK` 是会话级命名锁（名长上限 64），连接断开自动释放|[migrations.cpp](../../src/storage/migrations.cpp#L91-L122)、[000_schema_migrations.sql](../../db/migrations/000_schema_migrations.sql)|多节点启动抢跑迁移，或假设 DDL 失败后 `ROLLBACK` 能还原表结构|

## 3　面试官常见提问及追问

### Q1（基础 / 任务卡首问）：为什么不能把事务里的三条 SQL 各自交给连接池去执行？

- **30 秒参考回答**：因为 MySQL 的事务状态（`START TRANSACTION`、未提交修改、会话变量、行锁、`LAST_INSERT_ID()`）全部绑定在**单条物理连接（会话）**上。如果三条 SQL 各自向池租借连接，只要并发稍微起来就可能分到不同连接，导致“不在同一个事务里”、回滚无效、甚至把未提交事务遗留在某条连接上污染后续请求。
- **深入解释**：M03 通过 `Transaction` 独占一个 `boost::mysql::pooled_connection lease_`，从 `SET SESSION ...` → `START TRANSACTION` → 全部 `statements_` → `COMMIT`/`ROLLBACK` 全部都在同一个 `lease_` 上串行完成（单连接最多一条在途 SQL），最后在 `finish()` 通过 `lease_ = {}` 触发重置归还。
- **源码/测试证据**：[transaction.cpp](../../src/storage/transaction.cpp#L20-L110)、[db_tests.cpp](../../tests/db/db_tests.cpp#L91-L128)（第二条写报 `1062` 后确认回滚且同 `CONNECTION_ID()` 复租清洁）。
- **下一层追问与边界**：为什么 `MySqlRuntime::async_acquire` 在暴露 `pooled_connection` 时还要特别约束调用方禁止乱用 `return_without_reset()`？因为 Boost.MySQL 默认析构会发 `COM_RESET_CONNECTION`（审核 R3），只有确信会话状态零改动时（如刚拿出来就发现超时未发任何 SQL，见审核 O1）才适合跳过重置。

### Q2（基础）：MySQL 默认是 `REPEATABLE READ`，为什么 RelayIM 在租约事务开始前显式设为 `READ COMMITTED`，归还时又如何防止污染下一个租户？

- **30 秒参考回答**：`READ COMMITTED` 在每次语句执行时读取最新已提交快照，且锁行为更收敛（减少间隙锁范围），更契合 IM 系统“写前先按主键锁定读、提交后立即可见”的访问模式。归还时依靠 `pooled_connection` 析构默认触发 `COM_RESET_CONNECTION` + `SET NAMES`，自动把会话隔离级别恢复回服务端默认值（`REPEATABLE-READ`），同时清掉用户变量和残余事务。
- **深入解释**：M03 的双终端 M03-B 与 `db_transaction` 都直接验证了这一闭环：第一次租借故意写入 `SET @m03_marker = 1`，归还后第二次租借事务内查询得到 `@@session.transaction_isolation == READ-COMMITTED` 且 `@m03_marker IS NULL`；事务回滚归还后再租借直接查，得到同一 `CONNECTION_ID()`、`@@autocommit == 1` 且 `@@transaction_isolation == REPEATABLE-READ`。
- **源码/测试证据**：[transaction.cpp](../../src/storage/transaction.cpp#L29)、[db_tests.cpp](../../tests/db/db_tests.cpp#L99-L125)。
- **下一层追问与边界**：如果某条事务读完群成员还要插入收件箱，光设 `READ COMMITTED` 够吗？不够，普通 `SELECT` 仍是快照读，关键状态读取必须配合 `SELECT ... FOR UPDATE` 锁定读（见 [M03 锁 Demo](../../tests/db/lock_demo.cpp) 与 [数据契约](../../contracts/storage.md)）。

### Q3（基础）：为什么 MySQL 的 DDL 迁移不能放进 `START TRANSACTION ... COMMIT` 里一次性回滚？如果 DDL 执行成功但写版本账本前进程崩溃，下次迁移怎么恢复？

- **30 秒参考回答**：因为 MySQL 中 `CREATE TABLE`、`ALTER TABLE` 等 DDL 会触发**隐式提交**，哪怕之前执行了 `START TRANSACTION`，遇到 DDL 也会立即提交且无法回滚。如果 DDL 已成功但紧接着写 `relayim_schema_migrations` 前进程崩溃，下次重跑时账本里没有该版本，迁移器会从同一版本重新执行；因此 M03 要求每文件单条可信且**可安全重跑的幂等 DDL**（如 `CREATE TABLE IF NOT EXISTS`），先执行成功再记账。
- **深入解释**：`migrate()` 还做了三道防护：① 拒绝 `multi_queries = true` 防止一个文件里半成功半失败；② 获取 `GET_LOCK(CONCAT('relayim:', LEFT(DATABASE(), 56)), 5)` 防止两个迁移进程同时执行；③ 严格比对账本 `(version, name)` 必须是本地清单的前缀，拒绝已入账脚本改名或旧版清单访问新版数据库。
- **源码/测试证据**：[migrations.cpp](../../src/storage/migrations.cpp#L74-L124)、[db_tests.cpp](../../tests/db/db_tests.cpp#L225-L280)（先在观察连接预先建好 `upgrade_m03_b` 模拟崩溃窗口，再并发启动两个迁移者验证只记账一次）。
- **下一层追问与边界**：当前账本只核对 `(version, name)` 不核对文件内容哈希，如何防误改已发布脚本？当前靠 Git 评审与契约约定（已发布迁移只追加）；如果以后需要更强约束，可给账本增加 SHA-256 校验列。

### Q4（项目追问）：当客户端已发出 `COMMIT` 但连接断开或超时，为什么必须返回 `UNKNOWN` 而不能当成失败回滚？为什么在 `SELECT ... FOR UPDATE` 被 `cancel_at` 超时取消后，不能在原连接上立刻补发一条 `ROLLBACK`？

- **30 秒参考回答**：两件事的本质都是**网络通信不再提供确定性语义**：
  1. `COMMIT` 报文发出后，MySQL 可能已经落盘提交只是回包丢了。如果当成失败，客户端换个新键重发就会产生重复消息；必须报 `DbStatus::unknown`，由上层用原业务键 `(sender_id, cid)` 核对。
  2. `cancel_at` 超时取消（`operation_aborted`）直接打断在途读写，TCP 流里可能还残留一半响应字节，此时往原连接发 `ROLLBACK` 只会导致协议帧错位。正确做法是丢弃/重置该连接（`lease_ = {}`）。
- **深入解释**：`Transaction::advance()` 在 `result_.phase == TxPhase::commit` 时将 `error.status` 设为 `DbStatus::unknown`，并且通过 `mysql::is_fatal_error(ec)` 决定是否补发 `ROLLBACK`。经核对 Boost 1.92.0 `is_fatal_error.ipp`，`1062` 等服务端业务错误与客户端参数格式化错误返回 `false`（可安全在同连接发 `ROLLBACK`），而网络/SSL/协议错与 `operation_aborted` 返回 `true`（必须交池重置或重连）。
- **源码/测试证据**：[transaction.cpp](../../src/storage/transaction.cpp#L43-L110)；审核反例 `CE1`（回环代理截断 `COMMIT` 响应实证返回 `DbStatus::unknown` 且服务端 `id=101` 已提交）、`CE3a`（格式化错同连接回滚）、`CE3b`（对端长持锁不回滚时池在 `ping_timeout` 后重连新 `CONNECTION_ID()`）。
- **下一层追问与边界**：如果对端一直持有行锁不放，取消后的连接池在 `reset_in_progress` 阶段会等多久才断开重连？会等到 `pool_params::ping_timeout`（Boost.MySQL 默认 `10s`），因此生产配置应显式收紧 `ping_timeout`（审核 R2）。

### Q5（项目追问）：数据库慢查询或连接池耗尽时，为什么不会卡死 `relay-server` 的 `PING -> PONG` 心跳？`async_acquire` 为什么要做 `post` 前的 `pending` 原子限额？

- **30 秒参考回答**：因为 M03 全程使用 Boost.MySQL 异步 I/O，没有在 Asio 线程上调用任何同步等待或阻塞读；连接池满时请求只是挂在池内部异步等待队列里，事件循环依然可以立即处理 `PING` 并写回 `PONG`。在 `asio::post` 前用 CAS 限制 `pending`，则是为了把“已经 `post` 但还没被 `strand` 调度到”的请求也纳入背压，防止请求雪崩撑爆内存。
- **深入解释**：`db_busy`（M03-C）把 M02 的 `Listener` 与 `max_size=1, max_pending=1` 的 `MySqlRuntime` 装配在**同一个单线程 `io_context`** 里。占满唯一连接并塞满唯一等待槽后，第三个租借请求立即返回 `false`（等价 `BUSY`），真实回环 TCP 发出的 `PING` 仍在等待到期前收到 `PONG`，随后第二个请求按期返回 `DbStatus::busy`。
- **源码/测试证据**：[mysql_runtime.cpp](../../src/storage/mysql_runtime.cpp#L56-L65)、[db_tests.cpp](../../tests/db/db_tests.cpp#L148-L198)。
- **下一层追问与边界**：若数据库离线（端口不可达或鉴权失败），挂起的 `async_acquire` 会立即报 `unavailable` 吗？不会立即报错，池会按 `retry_interval` 在后台重试，直到 `deadline` 到期报 `no_connection_available` 并映射为 `DbStatus::busy`（审核 R3）。

### Q6（项目追问）：Boost.MySQL 文档专门警告 `connection_pool(thread_safe=true)` 搭配 `cancel_after`/`cancel_at` 容易产生竞态，M03 的 `MySqlRuntime` 是怎么解决的？

- **30 秒参考回答**：`MySqlRuntime::State` 创建了一个外层 `State::strand`，把它作为 `connection_pool` 的构造执行器，同时设置 `params.thread_safe = true` 和 `params.connection_executor = {}`。这样 `asio::cancel_at` 内部创建的并行定时器与池的 `exit_strand` / 连接操作回调都运行在同一个 `State::strand` 上，从根本上消除了跨线程取消信号竞态。
- **深入解释**：核对 Boost 1.92.0 源码（`timed_cancel_op.hpp` 与 `connection_pool_impl.hpp`），`pool.async_get_connection` 的 `thread_safe` 模式只保护池自身内部状态，不保护外层 `cancel_at` 创建的 `basic_waitable_timer`。通过将外层 `strand` 注入池并令 `connection_executor` 留空，定时器回调、取消信号触发和所有 `any_connection` 完成回调都被同一 `strand` 串行。代价是同一运行时内多连接的回调分发和 `with_params` 格式化会串行，M11 需实测评估（审核 R2）。
- **源码/测试证据**：[mysql_runtime.cpp](../../src/storage/mysql_runtime.cpp#L16-L35)；审核 `CE2` 4 线程 `io_context` + 8 生产者并发压测在 TSan（`setarch x86_64 -R`）下 0 数据竞争。
- **下一层追问与边界**：如果未来压测证明外层 `strand` 成为瓶颈怎么办？可以按连接池分片（每个 I/O 线程一个 `MySqlRuntime` / 独立 `strand`），或者让 `connection_executor` 按连接独立绑定各自 `strand` 并分别维护定时取消。

## 4　现场手写或画图

### 题 1（画图 + 问答，来自 M03 任务卡）：画出池、租约与请求对象的引用及析构顺序

- **输入前提**：`MySqlRuntime` 持有 `shared_ptr<State>`，`State` 内有 `connection_pool pool`；`Transaction` 由 `shared_ptr` 托管并持有 `pooled_connection lease_`；`pool.async_get_connection` 与 `lease_->async_execute` 均在途。
- **要求**：
  1. 画出 `MySqlRuntime`、`State`、`connection_pool`、`pool_impl`、`Transaction`、`pooled_connection` 之间的拥有箭头；
  2. 说明如果上层先调用 `runtime.stop()` 并销毁 `MySqlRuntime`，在途 `Transaction` 结束时的完整析构与归还顺序。
- **失败判据**：认为 `MySqlRuntime` 析构会立刻销毁 `pool_impl` 导致在途 `lease_` 悬空；忽略 `pooled_connection` 内部持有 `shared_ptr<pool_impl>`；忽略 `Transaction::finish()` 里必须先 `lease_ = {}` 再调 `handler_`（或理解其释放时机）。
- **参考解答**：结构图见 [M03.md](M03.md) 第 2 节 `classDiagram`。`MySqlRuntime` 析构只调用 `stop()` 并递减 `State` 的引用计数（等待回调排空）；只要在途 `Transaction` 持有 `lease_`（其内部 `impl_.pool` 保活 `pool_impl`），`pool_impl` 就不会提前释放；`Transaction::finish()` 执行 `lease_ = {}` 归还节点并触发池收尾，回调完成后最后一个 `shared_ptr<Transaction>` 析构释放 `Transaction`。
- **本人答案**：待本人独立完成并另存至 `docs/learning/M03-personal.md`。

### 题 2（手写核心状态机）：手写 `Transaction::advance`、`fail` 与 `finish`

- **输入前提**：类内含 `result_`（`TransactionResult`）、`active_`（`bool`）、`lease_`（`pooled_connection`）、`control_result_`（`mysql::results`）、`handler_`（`TransactionHandler`）及 `shared_from_this()`。
- **要求**：写出约 30–35 行代码，完整覆盖：`COMMIT` 阶段报错置 `unknown`、`!is_fatal_error(ec)` 且 `active_` 才发起独立 `2s` `ROLLBACK`、非 `ok` 清空 `results`、`lease_ = {}` 归还重置。
- **失败判据**：在 `TxPhase::commit` 报错时漏设 `DbStatus::unknown`；在 `operation_aborted` 等致命错误上继续发 `ROLLBACK`；在 `finish()` 前忘记清空 `result_.results`；`ROLLBACK` 复用已过期的业务 `deadline_` 导致回滚根本发不出去。
- **参考解答**：见 [M03.md](M03.md) 第 4 节“关键代码 3”及 [transaction.cpp](../../src/storage/transaction.cpp#L43-L110)。
- **本人答案**：待本人独立手写并另存至 `docs/learning/M03-personal.md`。

## 5　复习安排

- **当天**：精读 [M03.md](M03.md)，对照 [M03 手册](../testing/M03.md) 完成 M03-B 双终端复测并脱稿口述 90 秒参考稿。
- **第 3 天**：遮住文档重画“池/租约/事务对象所有权图”和“`Transaction` 异常分流状态图”，手写 `advance` / `fail` / `finish`。
- **第 7 天**：按 Q1–Q6 逐题自测追问，重点练习解释“为什么 `operation_aborted` 不能补发 `ROLLBACK`”以及“为什么 DDL 迁移需要 `GET_LOCK` + 幂等 SQL”。
- **记录位置**：本人原答、错误修正与简历草稿（须等本人实际复测与理解确认后整理）另存至 `docs/learning/M03-personal.md`。
