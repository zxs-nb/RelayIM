# M10 面试复习资料（审核后）

- **模块**：M10（故障验收与部署）
- **最终 PASS 候选（完整 Git 哈希）**：`6403356db722f1d2185ec792fa9aff88829aff77`（分支 `feat/m10-fault-deploy`，基线 `c89a0cf422648c6314efd324e49870cdffed81f3`）
- **独立审核报告**：[M10-r1.md](../review/M10-r1.md)（裁决 `PASS`，0 项确认 P0/P1/P2 缺陷）
- **实测范围说明**：四预设回归（Debug `61/61`、Release `57/57` 且洁净 `cmp` 一致、ASan `61/61`、进程级 `setarch x86_64 -R` TSan `61/61`）、M09 归档回退（`mid=1058`）、M10-B 联合回放与独立反例 `CE-1`/`CE-2`/`CE-3` 已实测通过；默认 ASLR 下 TSan 映射受限（`1/7`，退出 `8`，0 data race）；**不含** MySQL 主从高可用、磁盘介质损坏、Nginx 自身高可用、公网 TLS 及高并发压测（M11）以及本人 M10-B 验收记录。

## 1　一页速记

- **解决的问题**：搭起回环 Nginx `stream` 双节点部署栈，修复异步服务优雅停机在等锁期间提前 `EOF` 的缺陷，并用确定性进程屏障验证 F01/F02/F03/F04/F06/F10 故障恢复及 M09 兼容回退。
- **核心设计**：① Nginx `stream` 仅做 L4 新连接负载均衡与被动摘除（`max_fails=1 fail_timeout=1s`）；② 停机采用“关监听 → 排空活跃会话（`waiting_` + `queue_`）→ 最后会话注销锁外回调停 Redis 与 MySQL 池 → `io_.run()` 自然退出”；③ 原子 `gate_` + `strand_` 私有状态 + `++generation_` 定时器代次防护 + `Frame` RAII 双层字节预算；④ 故障钩子通过 `RELAYIM_DM_TEST_BARRIERS` 仅编译进非 Release 的 `dm_test_server`；⑤ 所有失败路径靠客户端本地 SQLite `pending` 与原 `cid` 重试收敛。
- **关键 API**：`Listener::stop()`、`SessionDirectory::when_empty()` / `remove()`、`Session::await_result()` / `complete_reply()` / `begin_drain()` / `written()`、`verify_lab()`。
- **常见坑**：① 误以为 Nginx 能无感迁移已建立的旧 TCP 长连接；② 收到 `SIGTERM` 直接 `io_context::stop()` 或立刻停连接池导致丢失在途 `STORED`；③ `begin_drain()` 或 `written()` 忘记判断 `waiting_`，导致先前的 `CHANGED` 写完时提前关断仍在等 DB 的会话；④ 在 `SessionDirectory::mutex_` 持锁区直接调 `drained_` 回调引发重入死锁；⑤ 把 `COMMIT` 阶段断连的 `UNKNOWN` 当成回滚而换 `cid` 重发；⑥ 在生产二进制里保留故障开关或用 `sleep` 猜提交时点。
- **30 秒讲述参考稿（参考草稿，待本人亲测并确认后修改，勿直接当作本人经历）**：
  > “在 RelayIM 的 M10 故障验收与部署模块里，我用独立 Nginx `stream` 把回环 `9100` 转发到双节点 A/B，并修复了服务端停机排空的竞态：之前等数据库锁时写队列为空，`SIGTERM` 会提前 EOF。现在引入 `waiting_` 状态和 `SessionDirectory::when_empty()` 锁外栅栏，确保在途业务回复写完再停 Redis 和 MySQL 连接池、超时只记未决 `cid`，同时用 `SIGSTOP` 确定性屏障验证提交前后宕机、`COMMIT` 回程丢失 `UNKNOWN`、Redis 离线补拉、停库无假确认及回退到 M09，Release 二进制完全隔离故障钩子。”
- **90 秒讲述参考稿（参考草稿，待本人确认）**：
  > 在 30 秒基础上展开三层：① **代理与状态边界**：Nginx `stream` 是 L4 透传，只在新连接失败时被动摘除节点，旧 TCP 连接断开后客户端必须重连并重建会话身份，业务靠原 `cid` 幂等查回、接收端靠逐账号连续 `seq` 补拉。② **优雅停机调用链**：`ServerApp` 收到信号后先让 `Listener::stop` 关 `acceptor_`、取消重试定时器、通知会话排空；`Session` 用 `waiting_` 护住在途认证/发送/同步/好友/群请求，`written()` 检查 `draining && !waiting_` 防止旧 `CHANGED` 帧写完误关会话，最后一个会话 `remove()` 锁外触发 `when_empty` 后才停 Redis 和 MySQL 池，避免提前断池或重入死锁；`--drain-ms` 超时只终止等待并打印未决 `cid`，底层租约仍按各自期限安全清理。③ **故障证据与隔离**：F01/F02 用 `SIGSTOP` 精确命中事务前后，F03 丢弃 `COMMIT` 回程实证 `UNKNOWN` 原键收敛（并有独立 `SEND_GROUP` 反例证实新成员不会补收旧消息），F10 停库期间 40 并发触发 `max_pending=32` 保护且 `PING` 保持 `1.2ms` 响应；全部屏障仅编译进非 Release 的 `dm_test_server`，干净构建与 Release 逐字节一致。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|L4 TCP 代理与有状态连接|TCP 连接绑定四元组与内核状态，对端后端进程退出时代理无法把旧字节流无缝迁给另一节点|[deploy/nginx.conf](../../deploy/nginx.conf#L10-L23)、[tests/fault/demo.py](../../tests/fault/demo.py)|指望 Nginx 把已登录到 A 的长连接无感切到 B；实际旧连接必然收到 EOF，须客户端重连重登|
|优雅停机（Graceful Shutdown）|停机顺序应为“摘除新流量 → 排空在途请求 → 停下游依赖池 → 回收线程”，超时记录未决任务|[src/app/main.cpp](../../src/app/main.cpp#L114-L148)、[src/net/listener.cpp](../../src/net/listener.cpp#L66-L77)、[src/net/session_directory.cpp](../../src/net/session_directory.cpp#L38-L59)|收到 `SIGTERM` 立刻 `io_.stop()` 或关池，导致在途已提交事务丢回复、客户端频繁重试或悬空崩溃|
|分布式提交不确定（两军问题）|`COMMIT` 发出后回程断链，客户端无法区分已提交还是已回滚，只能返回 `UNKNOWN` 并以幂等键重试仲裁|[src/storage/transaction.cpp](../../src/storage/transaction.cpp#L47-L50)、[tests/fault/unknown.py](../../tests/fault/unknown.py)|把 `COMMIT` 超时当失败回滚并自动换新 `cid` 重发，直接制造重复消息|
|Asio 定时器取消竞态|`timer.cancel()` 只能取消未触发的等待，无法撤回已进入执行器就绪队列的到期回调|[src/net/session.cpp](../../src/net/session.cpp#L54-L65) `generation = ++generation_`|取消定时器后不校验代次，导致排空阶段或下一状态被旧超时回调误杀|
|通知平面与存储真相解耦|Pub/Sub 是可丢弃的加速提示，恢复必须依赖持久化状态与单调递增游标定期补拉|[src/notify/redis_notifier.cpp](../../src/notify/redis_notifier.cpp#L85-L99)、[tests/fault/replay.py](../../tests/fault/replay.py#L70-L89)|把 Redis 当唯一投递通道或停服期间直接报错拒绝写入，导致丢消息或系统整体不可用|
|确定性故障注入与生产隔离|用进程信号/条件屏障精确控制时序，并在编译期剥离测试钩子，防止后门流入发布物|[CMakeLists.txt](../../CMakeLists.txt#L254-L259)、[tests/message/commit_barrier.hpp](../../tests/message/commit_barrier.hpp)|用 `sleep` 猜事务阶段导致测试脆弱，或在 Release 二进制中开放故障指令环境变量|

## 3　面试官常见提问及追问

### Q1（基础）：为什么 Nginx 不能把已断掉的 A 节点上的旧 TCP 会话直接转给 B 节点？

- **30 秒回答**：因为 TCP 连接有独立的内核四元组状态、序列号和协议帧缓冲，应用层还绑定了节点内存里的登录态（`uid_`）与读链状态。A 退出时 Nginx 只能关闭旧连接（给客户端发 EOF/RST），并只在**新建连接**时把客户端切到 B，客户端必须重新登录重建身份。
- **深入解释**：在 RelayIM 中，`Session` 里的 `uid_`、写队列 `queue_`、帧缓冲 `body_` 和在途请求 `waiting_` 全部只在 A 节点进程内；且 B 无法凭空接管客户端已发送了一半的 TCP 字节流。`deploy/nginx.conf` 配置 `max_fails=1 fail_timeout=1s` 和 `proxy_next_upstream on`，只在连接上游 B/A **建立握手阶段**失败时重试另一后端。`demo.py` 通过返回后端 pid 实证了：A 停止后旧连接读到 EOF，原 B 连接不受影响，新连接才会切到 B。
- **源码 / 测试证据**：[deploy/nginx.conf](../../deploy/nginx.conf#L10-L23)、[tests/fault/demo.py](../../tests/fault/demo.py#L36-L56)。
- **下一层追问与边界**：如果 A 节点没有退出（TCP 端口仍通）但进程卡死不回包，Nginx `stream` 开源版能自动摘除它吗？不能，`max_fails` 被动摘除仅对新建上游连接失败或超时生效，已连通后假死仍需客户端应用层超时、断开重连。

### Q2（基础）：收到 `SIGTERM` 时，为什么不能直接调用 `io_context::stop()` 或立刻停掉 MySQL 连接池？

- **30 秒回答**：直接 `io_.stop()` 会截断事件循环，正在写回客户端的 `STORED` 和正在执行析构释放的预算回调都会丢失；立刻停 MySQL 连接池则会让排空窗口内尚未租到连接的在途请求直接失败，增加不必要的重试与 `UNKNOWN`。
- **深入解释**：正确顺序是 `Listener::stop()` 先关 `acceptor_` 阻止新连接、取消重试定时器、对现有会话触发 `drain()`，等所有会话完成在途请求或到达 `--drain-ms` 超时注销后，`SessionDirectory::when_empty()` 才在锁外调用 `redis_->stop()` 与 `auth_->runtime.stop()`。此时没有新的 I/O 事件再投递，所有工作线程自然从 `io_.run()` 返回并 `join()`。
- **源码 / 测试证据**：[src/app/main.cpp](../../src/app/main.cpp#L114-L148)、[src/net/listener.cpp](../../src/net/listener.cpp#L66-L77)、[src/net/session_directory.cpp](../../src/net/session_directory.cpp#L38-L59)；基线复现记录见 [M10 手册](../testing/M10.md#先失败再修复)。
- **下一层追问与边界**：如果 `--drain-ms` 设成 150ms，是不是整个服务端进程 150ms 内必定退出？不是。`--drain-ms` 仅限制会话等待响应的时间；已经交给数据库的事务（4s SQL + 2s 回滚 / 200ms 断连）与 `CpuPool` 哈希计算仍按各自独立期限收尾。

### Q3（项目追问）：排空期间已有一帧 `CHANGED` 正在异步写，同时 `SEND_DM` 正在等数据库行锁，怎么保证既不丢 `STORED` 也不继续处理后面的 `PING`？

- **30 秒回答**：靠 `Session` 的 `waiting_` 标志配合两处判断：`written()` 只有在 `state_ == State::draining && !waiting_` 时才关闭会话，防止 `CHANGED` 写完成提前关断；`complete_reply()` 在 `State::draining` 下只把 `STORED` 入队而不重调 `read_first()`，自然丢弃后续 `PING`。
- **深入解释**：进入 `SEND_DM` 时 `await_result()` 把 `waiting_` 置 `true` 并暂停读链。此时收到 `drain()`，`begin_drain()` 检查 `queue_.empty() && !waiting_` 不成立，只切换 `state_=draining` 并设排空定时器。若旧的 `CHANGED` 先写完，`written()` 看到 `waiting_ == true` 会继续等待。等数据库结果回来，`complete_reply()` 置 `waiting_=false`、清 `pending_cid_` 并把 `STORED` 入队；写完 `STORED` 后 `written()` 看到队列为空且 `!waiting_`，这才调用 `close()`。若排空定时器先到期，超时回调记录 `pending_cid_` 后关闭会话，迟到的存储回调会被 `gate_ != Gate::stopped` 与 `waiting_` 拦下。
- **源码 / 测试证据**：[src/net/session.cpp](../../src/net/session.cpp#L272-L285)、[第 349–380 行](../../src/net/session.cpp#L349-L380)；独立反例 `CE-1b`（`CE1_AB_PASS`）与 `CE-1c`（`JOIN_GROUP` 排空）。
- **下一层追问与边界**：排空定时器如果在 `complete_reply()` 之前已就绪、但在 `complete_reply()` 之后才执行，会不会误杀会话？不会，因为 `complete_reply()` 之后进入写完关闭前虽未再调用 `arm()`，但如果写完前触发，记录的 `pending_cid_` 已被 `clear()`，不会误报未决键；而在 `open -> draining` 的 `arm()` 切换中，`++generation_` 保证旧的 `idle` 定时器不会误杀排空会话。

### Q4（项目追问）：客户端发出 `COMMIT` 后数据库连接断开返回 `UNKNOWN`，为什么绝不能把它当成失败回滚或自动换新 `cid` 重发？

- **30 秒回答**：因为 TCP 断开前 MySQL 可能已经把事务刷盘提交，只是回包丢在网络上；如果当成回滚并换新 `cid` 重发，主库就会插入两条逻辑相同的消息。必须保留原 `cid` 重试，让主库唯一索引 `(sender_id, cid)` 裁决。
- **深入解释**：`Transaction::advance()` 在 `result_.phase == TxPhase::commit` 遇到任何错误都置 `DbStatus::unknown`，并强制走 `close_and_finish()` 关闭并丢弃该租约底层连接（触发池重连），绝不在可能残留迟到响应包的连接上发后续语句。上层把 `UNKNOWN` 标为 `retryable=true` 返给客户端。客户端保留本地 SQLite `pending` 原记录重发，服务端 `lookup()` 查到已提交即原样返回旧 `mid`，查不到才重跑事务。
- **源码 / 测试证据**：[src/storage/transaction.cpp](../../src/storage/transaction.cpp#L47-L50)、[第 103–145 行](../../src/storage/transaction.cpp#L103-L145)、[tests/fault/unknown.py](../../tests/fault/unknown.py)；独立反例 `CE-2` 进一步验证了群发 `UNKNOWN` 后新成员 `u3` 入群再重试，不会给 `u3` 补发旧消息。
- **下一层追问与边界**：本轮 `unknown.py` 只验证了“实际已提交但回包丢失”这一支，如何保证“实际未提交”这一支也安全？未提交路径等价于 F01（`before-commit` 已实证 `rows=0, copies=0`），原 `cid` 重试时 `lookup()` 查无记录会重新进入 `append()` 正常提交一次。

### Q5（项目追问）：MySQL 主库宕机期间，服务端会发生什么？如何防止请求堆积打爆内存且让无关 `PING` 保持响应？

- **30 秒回答**：因为所有数据库访问走 `MySqlRuntime` 异步连接池且有 `max_pending=32` 队列上限，不会阻塞 Asio I/O 线程，所以无关连接的 `PING -> PONG` 仍毫秒级响应；队列满后新请求立即返回 `BUSY(retryable=true)`，不会无界积压内存，也绝不返回虚假 `STORED`。
- **深入解释**：`async_acquire()` 用原子计数 `pending_` 与 `max_pending`（`LabAuth` 配置为 `32`）做无锁准入控制，超限立即同步返回 `false` 映射为 `BUSY`。已入队的请求受 `acquire_deadline`（`2s`）和池断连超时限制，到期返回 `BUSY`/`TEMPORARY`。独立反例 `CE-3` 在停库时用 40 个并发连接同时 `SEND_DM`，实测 39 个 `BUSY`（含 7 个 `<0.5s` 快速拒绝）、1 个 `TEMPORARY`，期间 `9100`/`9101` 探活 `PING` 耗时仅 `1.2ms`。
- **源码 / 测试证据**：[src/storage/mysql_runtime.cpp](../../src/storage/mysql_runtime.cpp#L54-L95)、[src/app/main.cpp](../../src/app/main.cpp#L81-L82)；`fault_database-offline` 与独立反例 `CE-3`。
- **下一层追问与边界**：如果客户端在停库期间连续收到 `BUSY`，本地 SQLite 会怎么处理？保持 `pending` 状态不删除，退避重试或等待人工执行 `retry 原cid`；恢复后只有核对确认 `mid` 才更新为 `stored`。

### Q6（设计取舍）：应用双节点部署和数据库高可用有什么本质区别？当前版本回退到 M09 二进制的前提与边界是什么？

- **30 秒回答**：应用双节点（A/B）解决的是单台接入进程退出或重启时的连接与算力冗余，但共用同一台 MySQL 主库；主库仍是一个单点故障域，只有 MySQL 主从复制、自动选主/切换与持久化校验才能实现数据库高可用。
- **深入解释**：回退到 M09 的前提是本轮**没有改协议和表结构**（仍为 `008` 账本与兼容的 `pending`/SQLite 格式），所以回退时只需先关入口和 M10 节点、保留卷和表、启动 M09 `relay-server`、重跑探活即可（`rollout.py` 实证 `mid=1058` 份数 1）。边界在于：M09 没有排空在途等待修复，回退前应先停止新请求并核对 `pending`；也不能盲目回退到不认识群消息的 M08 或更早版本。
- **源码 / 测试证据**：[deploy/lab.yml](../../deploy/lab.yml)、[tests/fault/rollout.py](../../tests/fault/rollout.py)、[M10 手册](../testing/M10.md#附加实验与回退)；`M10-r1` 实测从 `git archive c89a0cf...` 构建回退通过。
- **下一层追问与边界**：如果后续要上真实生产级 MySQL 高可用，RelayIM 的哪条假设需要重新审核？主从切换期间要防止脑裂双写、确认从库只读不误读过期游标，并明确半同步刷盘策略与 `RPO`/`RTO`。

## 4　现场手写或画图

### 练习 A：手写无死锁的 `SessionDirectory::remove` 与 `when_empty` 排空栅栏

- **前提**：类内已有 `std::mutex mutex_;`、`std::unordered_map<std::uint64_t, Entry> sessions_;`、`std::function<void()> drained_;`。`when_empty(done)` 在监听器停止接入后仅调用一次。
- **要求**：写出 `remove(id)` 和 `when_empty(done)`，满足：① 无论最后一个会话在 `when_empty` 之前还是之后注销，`done` 均**恰触发一次**；② 回调内可安全调用 `size()` 或 `pending_keys()` 不死锁。
- **失败判据**：持锁调用 `done()`；先判断 `empty()` 再解锁后直接调用导致竞态漏触发或双触发；忘记 `std::move(drained_)` 置空回调。
- **本人解答**：*（待本人遮住参考答案独立完成后填写至 `docs/learning/M10-personal.md`）*
- **参考解答**：见 [src/net/session_directory.cpp](../../src/net/session_directory.cpp#L38-L59)。

### 练习 B：画出 `Session` 排空期间“在途 `CHANGED` 写完成 + `SEND_DM` 等锁 + 尾随 `PING`”的时序图

- **前提**：`Session` 处于 `open`，正在异步写一帧 `CHANGED`，紧接着收到 `SEND_DM` 与 `PING` 并阻塞在数据库行锁，此时进程收到 `SIGTERM`。
- **要求**：画出两条分支——① `--drain-ms` 内数据库解锁返回 `STORED`；② `--drain-ms` 超时后数据库才返回迟到结果。标明 `state_`、`gate_`、`waiting_`、`pending_cid_` 与 `generation_` 的每次变化。
- **失败判据**：在 `CHANGED` 写完时就画了 `close()`；在 `draining` 下画了重调 `read_first()`；超时分支漏记 `pending_cid_` 或允许迟到结果发给已关闭连接。
- **本人解答**：*（待本人独立完成后填写至 `docs/learning/M10-personal.md`）*
- **参考解答**：见 [M10.md 第 3 节](M10.md#31-sigintsigterm-优雅停机与排空时序) 与 [src/net/session.cpp](../../src/net/session.cpp#L272-L394)。

## 5　复习安排

- **当天**：用 90 秒脱稿口述“为什么 Nginx 不能迁移旧 TCP + 排空时为什么要先等会话再停池”。
- **第 3 天**：遮住答案重画 `Session` 排空状态图与 F02/F03 联合恢复流程图，核对 [M10.md](M10.md)。
- **第 7 天**：一次一题自测 Q1–Q6，并动手完成练习 A（重点核对锁外回调）。
- **个人记录**：本人原答、疑问与纠错另存 `docs/learning/M10-personal.md`（不覆盖本文件）；简历表述须待本人完成 M10-B 亲测、确认个人理解与贡献后再形成。
