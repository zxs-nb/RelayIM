# M04 面试复习资料（审核后）

- **模块**：M04（注册、认证与连接目录）
- **最终 PASS 候选完整哈希**：`16e8d48aba03836cb2296ced57485c0b2195eae7`（分支 `feat/m04-auth`，基线 `b74f1957786079e3e7c11a7ff518eb931e6baaf7`）
- **审核报告**：[M04-r2.md](../review/M04-r2.md)（裁决：`PASS`，0 项确认缺陷）
- **实测范围与限制**：覆盖 MySQL `8.4.13`（`relayim_m04`，`127.0.0.1:33316`）下 `users` + `inbox_head` 迁移与单租约原子注册、libsodium Argon2id 交互档（`64 MiB`、实测单次约 `56–61 ms`）有界 `CpuPool(2, 8)` 卸载、CPU 与 DB 租约两阶段分离、`Session` 弱引用与 `poll(POLLRDHUP)` 迟到回调防护、同账号多连接 `SessionDirectory` 及双 PTY 无回显 CLI 验证；不包含消息投递（M05）、收件箱同步（M06）、跨节点 Redis 提示（M07）与大规模容量压测（M11）。以下项目讲述稿为**参考材料**，个人实际经历与简历表述须本人复测确认后使用。

## 1　一页速记

- **解决的问题**：在不阻塞 Asio 网络 I/O、不长占 MySQL 连接池租约的前提下，完成“用户行 + 收件箱头行”原子注册、抗枚举密码哈希登录认证、防伪造/防迟到会话身份绑定，以及同账号多设备连接目录管理。
- **真实设计**：
  1. **协议白名单**：`CommandParser` 强制 `REGISTER` / `LOGIN` 仅含 `v`、`type`、`rid`、`name`、`password` 五字段，禁传 `uid`/`sender_id`，解析后立即将 `Session::body_` 填 `\0`。
  2. **有界 CPU 池与两阶段分离**：`CpuPool(2, 8)` 在 `asio::post` 前用 CAS 限额（满额回 `BUSY`）；`REGISTER` 先做 CPU 哈希再借 DB 写双表事务，`LOGIN` 先查 DB **立即归还租约**后再进 CPU 校验（未知账号做同档 `hash` 空算防侧信道枚举），计算完立即 `sodium_memzero`。
  3. **暂停读链 + 弱引用 + `POLLRDHUP`**：认证在途时暂停 `read_first()` 保证同连接串行；回调只持 `weak_from_this()` 并回到 `Session::strand_` 调 `auth_live()`，通过非阻塞 `poll(POLLRDHUP)` 穿透可能缓存的粘包帧检测对端 `FIN`/半关闭，杜绝迟到绑定。
  4. **单表连接目录**：`SessionDirectory` 以监听器单调连接号 `id` 为键存 `{weak_ptr<Session>, uid}`，旧连接 `close()` 仅 `remove(old_id)`，同账号新连接完好保留。
- **关键 API**：`CpuPool::submit`、`AuthService::start`、`MySqlUsers::{create, find}`、`Session::{authenticate, auth_live, auth_result}`、`SessionDirectory::{bind_user, remove, snapshot}`。
- **常见坑**：在 Asio I/O 线程直接跑 Argon2id 拖死 `PING`；拿着数据库连接租约去算 60ms 密码哈希；应用层先 `SELECT` 再 `INSERT` 判重或分两次借连接写 `users` 与 `inbox_head`；注册遇到 `UNKNOWN` 后重发 `REGISTER` 把 `NAME_TAKEN` 误当成功；用 `uid` 覆盖式当连接表主键导致旧连接断开误踢新连接；测试里用字符串前缀匹配 `uid=1` 误放行 `uid=10`。
- **证据边界**：独立忽略目录 `debug`、`release`、`asan`、进程级 `setarch x86_64 -R` `tsan` 四套预设各 M04 `7/7`、全量 `24/24` 退出 `0`；`asan-ubsan` M04 `7/7` 退出 `0`；独立反例 `CE1`–`CE6`（含后序粘包 `[LOGIN][PING]`、透明代理截断 `COMMIT` 回包 `UNKNOWN -> LOGIN` 找回同一 `uid`、33 连接双重饱和 `SIGTERM` `259–287 ms` 排空退出 `0`）全部通过。

### 30 秒项目讲述（参考稿，个人经历待确认）

> RelayIM 的 M04 实现了账号原子注册、密码认证与本机多连接目录。我们用 libsodium 的 Argon2id（单次 64MiB、约 60ms）存储密码哈希，为了不阻塞 Asio 事件循环也不占死数据库连接池，设计了 CAS 有界 `CpuPool(2, 8)` 并做两阶段分离——注册先算哈希再借单租约同事务写 `users` 和 `inbox_head`，登录先查库归还连接后再进 CPU 池校验；会话回调只持 `weak_ptr` 并在 `strand` 上用 `poll(POLLRDHUP)` 拦截半关闭迟到结果，连接目录按唯一连接 ID 管理同账号多终端在线。

### 90 秒项目讲述（参考稿，个人经历待确认）

> 在 M04 做注册认证与连接目录时，我们重点解决了四个工程边界问题。第一是 **CPU 慢哈希与 I/O、数据库租约的隔离**：本机实测一次 Argon2id 交互档哈希要约 60ms 和 64MiB 内存，如果在 Asio I/O 线程直接算会卡死所有连接的 `PING` 心跳，如果拿着数据库连接去算又会把 4 条连接池占满；所以我们封装了 `post` 前原子 CAS 限额的 `CpuPool(2, 8)`，超额直接返回可重试 `BUSY`，并把注册拆成“先 CPU 哈希 → 再借单连接事务插入 `users` 与 `LAST_INSERT_ID()` 的 `inbox_head`”，把登录拆成“先查库立即释放租约 → 再进 CPU 校验”，未知账号也做一次同档空算防止时序枚举。第二是 **`COMMIT` 回包丢失的恢复语义**：注册 `COMMIT` 阶段断连会返回 `UNKNOWN`，按协议不能重发 `REGISTER` 把 `NAME_TAKEN` 当成功，而是用原凭据 `LOGIN` 核对找回已提交的 `uid`，这一点通过透明 TCP 代理截断 `COMMIT` 响应做了实测验证。第三是**迟到回调防护**：认证期间暂停会话读链，回调只捕获 `weak_ptr<Session>`，回到会话 `strand` 后通过非阻塞 `poll(POLLRDHUP)` 检查对端是否已发 `FIN`，即使内核缓冲里粘包了下一帧也能准确识破断连、拒绝僵尸绑定。第四是**多终端连接目录**：`SessionDirectory` 用监听器单调连接 ID 做主键而非用 `uid` 覆盖，保证同账号双终端登录时关闭旧连接绝不影响新连接。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|密码哈希（Argon2id）与抗侧信道|快速哈希（MD5/SHA-256）易被 GPU 暴力破解；Argon2id 兼具时间与内存硬化（自带随机盐与参数编码）；未知账号需均衡耗时防枚举|[auth_service.cpp](../../src/auth/auth_service.cpp#L41-L66) `PasswordHasher`（`INTERACTIVE` 64MiB，未知账号调用 `hash(input)`）|明文/裸 SHA256 存库；用 `strlen` 截断含 `\0` 口令；查不到用户名立刻返回导致 1ms vs 60ms 账号枚举漏洞|
|Reactor I/O 线程与 CPU 工作池隔离|事件循环线程要求非阻塞短回调；重 CPU / 大内存任务必须卸载至有界线程池，并在入队前做容量背压|[auth_service.cpp](../../src/auth/auth_service.cpp#L11-L37) `CpuPool(2, 8)` CAS 限额|在 socket 读回调内直接跑 Argon2id 阻塞同线程所有连接；或无界 `asio::post` 导致并发哈希打爆宿主机内存（OOM）|
|唯一索引仲裁与会话级 `LAST_INSERT_ID()`|并发判重应由数据库 `UNIQUE KEY` 原子保证；MySQL `LAST_INSERT_ID()` 保存在单条物理连接上下文中，跨连接无效|[001_users.sql](../../db/migrations/001_users.sql) `uq_users_name`；[mysql_users.cpp](../../src/auth/mysql_users.cpp#L18-L39)|应用层“先 `SELECT` 再 `INSERT`”产生并发竞态；两条 `INSERT` 分别从池借连接导致 `LAST_INSERT_ID()` 串号或留下无头孤儿用户|
|`weak_ptr` 跨异步回调与 `POLLRDHUP`|异步外部任务不应强持有网络连接对象；暂停读事件期间 Linux 可用 `poll(POLLRDHUP)` 非阻塞探测对端 `FIN`（写方向关闭）|[session.cpp](../../src/net/session.cpp#L135-L157) `weak_from_this()` + `auth_live()`|回调捕获 `shared_ptr<Session>` 阻止断开连接释放；不检查 `POLLRDHUP` 导致客户端已发 `FIN` 仍短暂绑定进在线目录|
|连接 ID（Connection ID）与用户 ID（UID）分离|物理 TCP 会话是一次性的传输载体（1 对 1），业务用户可同时拥有多条会话（1 对 N），两者生命周期不同|[listener.cpp](../../src/net/listener.cpp#L56-L61) `++next_id_`；[session_directory.cpp](../../src/net/session_directory.cpp#L11-L40)|在目录中用 `unordered_map<uid, Session>` 单值覆盖，导致新设备登录顶掉旧条目或旧连接延迟断开时误删新设备路由|
|跨执行器优雅关停与 `executor_work_guard`|`io_context::run()` 在自身无挂起工作时即返回；外部线程池若稍后还需向 `io_context` 投递回调，必须持有 `work_guard` 并保证逆序析构|[auth_service.cpp](../../src/auth/auth_service.cpp#L92) `make_work_guard(executor)`；[main.cpp](../../src/app/main.cpp#L121-L128)|不加 `work_guard` 导致 `io_context` 提前退出销毁对象，随后 CPU 线程访问悬空引用引发 Use-After-Free|

## 3　面试官常见提问及追问

### Q1（基础 / 任务卡首问）：为什么不能在 Asio 的 I/O 处理函数（比如 `Session::respond`）里直接做密码哈希？

- **30 秒参考回答**：因为 Argon2id 是刻意设计的重 CPU + 大内存（交互档单次 `64 MiB`、本机实测约 `56–61 ms`）计算。`relay-server` 默认只有 4 个 `io_context::run()` 线程，每个线程同时服务几十上百条 TCP 连接；一旦在 I/O 回调里同步算密码哈希，只需 4 个并发注册或登录就会把所有 I/O 线程卡死 60ms 以上，连无关连接的 `PING -> PONG` 心跳和已有消息收发都会出现严重尾延迟抖动甚至超时断连。
- **深入解释**：M04 用 `CpuPool(2, 8)`（2 个专用工作线程、最多 8 个在途任务）承接 `PasswordHasher`。2 个并发线程峰值哈希工作区约 `128 MiB`，内存完全可控；第 9 个并发请求在 `CpuPool::submit` 的原子 CAS 处立即无阻塞返回 `false` → `ERROR BUSY (retryable=true)`，I/O 线程耗时仅微秒级。
- **源码/测试证据**：[hash_demo.cpp](../../tests/auth/hash_demo.cpp)（实测 ~56–61ms / 64MiB）、[auth_service.cpp](../../src/auth/auth_service.cpp#L23-L37)；`auth_session` 与审核反例 `CE4`（24 并发 `REGISTER` 打满 `CpuPool` 触发 `BUSY` 期间，另一条连接连续 5 次 `PING -> PONG` 零阻塞通过）。
- **下一层追问与边界**：为什么 `LOGIN` 还要特意“先查 MySQL 释放连接租约，再去 `CpuPool` 算哈希”，而不是在数据库事务回调里占着连接算哈希？因为 `LabAuth` 的 MySQL 连接池 `max_size = 4`，如果占着连接算 60ms 哈希，4 个慢登录就会把整个节点的数据库连接池锁死，连不需要算哈希的后续消息写入/拉取都会全部报 `BUSY`！

### Q2（基础 / 任务卡必考）：解释用户 ID（`uid`）与连接 ID（`id_`）的区别，并指出应该由谁在何时清理会话？

- **30 秒参考回答**：
  1. **连接 ID（`id_`）** 是单节点 `Listener` 每次 `accept` 新 TCP 连接时单调递增分配的本地无符号 64 位整数（`++next_id_`），从连接建立（匿名阶段）就唯一存在，不能跨连接或跨节点复用；**用户 ID（`uid`）** 是 MySQL `users` 表生成的持久化业务身份，一条连接刚开始 `uid_ == 0`（匿名），`REGISTER` 后仍为 `0`，只有 `LOGIN` 成功后才绑定一次 `uid`，且同一个 `uid` 可以同时对应多条并发连接（例如手机和电脑双端在线）。
  2. **清理责任**归属于**该连接自身的 `Session::close()`**（运行在自己的 `Session::strand_` 上，且通过 `if (state_ == State::closed) return;` 保证全生命周期只执行一次），清理时调用 `directory_->remove(id_)` **按连接 ID 精确删除自己那一条记录**，另有 `SessionDirectory::snapshot()` 在遍历时惰性擦除已 `expired()` 的弱引用兜底。
- **深入解释**：如果错误地让外部按 `remove_by_uid(uid)` 清理，当用户在终端乙（连接 1）和终端丙（连接 2）同时登录同一 `uid`，随后关闭终端乙时，就会把终端丙也从在线目录里误删掉，导致后续 M06/M07 推送 `CHANGED` 通知时漏掉在线的终端丙！
- **源码/测试证据**：[listener.cpp](../../src/net/listener.cpp#L56-L60)、[session.cpp](../../src/net/session.cpp#L272-L284)、[session_directory.cpp](../../src/net/session_directory.cpp#L11-L40)；M04-B（`cli_test.py`）与 `auth_session`（双连接登录 → 关旧连接 → `snapshot(uid)` 仍剩新连接且新连接 `PONG` 与 `ALREADY_LOGGED_IN` 均正常）。
- **下一层追问与边界**：为什么同一条已登录的 TCP 连接不允许通过发第二次 `LOGIN` 切换成另一个账号？（协议规定每连接只登录一次，退出即断开）。因为如果在同一条长连接上中途切换 `uid_`，此前以旧身份发起的在途异步操作、排队的推送通知以及客户端侧游标状态极易发生跨账号串扰，“退出即断开、重连从匿名开始”让单条 `Session` 的身份单调不可变（`0 -> uid`），状态机最干净且最安全。

### Q3（基础）：并发注册同一个用户名时，为什么不能在代码里“先 `SELECT` 检查不存在，再分别 `INSERT users` 和 `INSERT inbox_head`”？

- **30 秒参考回答**：两个原因：① **并发竞态（TOCTOU）**：在 `READ COMMITTED` 下两个并发请求同时 `SELECT` 都会看到“不存在”，接着同时 `INSERT`，应用层预查不仅挡不住冲突，还白白多一次数据库网络往返；② **部分失败产生孤儿数据**：如果 `users` 和 `inbox_head` 不在同一个连接租约的同一个事务里，一旦 `users` 插入成功而 `inbox_head` 插入失败（或进程崩溃），就会留下没有收件箱头行的损坏账号，后续 M05 给该用户发消息做 `SELECT last_seq FROM inbox_head WHERE uid=? FOR UPDATE` 时永远查不到行！
- **深入解释**：M04 直接在 `MySqlUsers::create` 中通过单次 `async_transaction` 在同一条租约连接上顺序执行 `INSERT INTO users(...)` 和 `INSERT INTO inbox_head(uid) VALUES (LAST_INSERT_ID())`。并发同名由 InnoDB 唯一索引 `uq_users_name`（`ascii_bin`）原子裁决：胜者提交两张表并返回 `results[0].last_insert_id()`，败者在 `statement_index == 0` 收到 `1062 er_dup_entry`，回滚后返回 `NAME_TAKEN`；若第二条写失败则整笔事务回滚，`users` 表不留任何孤儿行。
- **源码/测试证据**：[001_users.sql](../../db/migrations/001_users.sql)、[002_inbox_head.sql](../../db/migrations/002_inbox_head.sql)、[mysql_users.cpp](../../src/auth/mysql_users.cpp#L18-L39)、[mysql_test.cpp](../../tests/auth/mysql_test.cpp#L75-L105)（故意不建 `inbox_head` 表验证注册失败回滚后 `SELECT COUNT(*) FROM users` 等于 `0`；补齐迁移后并发同名恰 `1` 胜 `1` `NAME_TAKEN`）。
- **下一层追问与边界**：回滚之后下一个注册成功的账号 `uid` 为什么可能跳号（比如从 1 跳到 3）？因为 InnoDB 的 `AUTO_INCREMENT` 锁为了并发性能在语句分配后即使事务回滚也不会回收自增值，这完全符合 [存储契约](../../contracts/storage.md)（协议保证的是收件箱 `seq` 按用户连续递增，从不要求 `uid` 连续无间隙）。

### Q4（项目追问）：如果注册事务在服务端已经提交，但 `COMMIT` 的回包在网络上丢了，服务端返回 `UNKNOWN`（或客户端断线超时），客户端为什么绝对不能“重发 `REGISTER` 并把 `NAME_TAKEN` 当作注册成功”？

- **30 秒参考回答**：因为 `REGISTER` 请求没有携带只有本客户端才知道的幂等令牌，只传了公开想要的 `name` 和 `password`！如果收到 `UNKNOWN` 后重发 `REGISTER` 看到 `NAME_TAKEN` 就当成成功，万一刚才第一笔 `REGISTER` **其实没提交**，而在这几百毫秒窗口内**另一个人恰好抢注了同一个 `name`**，客户端把 `NAME_TAKEN` 当成功就会误以为自己拥有了别人的账号！唯一正确的恢复动作是用**刚才的原账号和原口令发起 `LOGIN`**：只有密码哈希匹配上了，才能证明库里那个账号确实是自己刚才建成功的，并安全拿回对应的 `uid`。
- **深入解释**：这也解释了为什么 `MySqlUsers::create` 在 `TransactionResult` 处于 `TxPhase::commit` 报错时必须如实向上层透传 `Status::unknown` → 协议层返回 `ERROR UNKNOWN (retryable=true)`，引导客户端进入“用原凭据 `LOGIN` 核实”分支；若 `LOGIN` 返回 `AUTH_FAILED`，说明刚才很可能未提交（或已被他人以不同密码抢注），再按注册冲突/重试流程处理。
- **源码/测试证据**：[contracts/protocol.md](../../contracts/protocol.md#L39-L58)、[mysql_users.cpp](../../src/auth/mysql_users.cpp#L11-L38)；独立审核反例 `CE2c`（透明 TCP 代理在观测到 `users` 与 `inbox_head` 已提交后立即掐断 `COMMIT` 回包，验证节点返回 `ERROR UNKNOWN (retryable=true)`，随后用原凭据 `LOGIN` 成功恢复同一 `uid`）。
- **下一层追问与边界**：为什么 M05 的 `SEND_DM` 可以用原命令直接重试，而 M04 的 `REGISTER` 要靠 `LOGIN` 核对？因为 `SEND_DM` 要求已登录身份 `sender_id` + 客户端生成的 UUID `cid` 组成 `(sender_id, cid)` 唯一幂等键并比对业务载荷；而 `REGISTER` 发生在匿名阶段、尚无 `sender_id`，此时提交在库里的 `pass_hash` 本身就充当了验证“是不是我建的”密码学凭据！

### Q5（项目追问）：客户端发出 `LOGIN` 后，在服务端 CPU 哈希还没算完时立刻关闭了 socket（甚至只是半关闭 `shutdown(SHUT_WR)`，或者粘包发了 `[LOGIN][下一帧]` 后关闭），服务端是怎么保证迟到的认证结果不会误绑定进 `SessionDirectory` 的？

- **30 秒参考回答**：靠三道防线协同：
  1. **暂停读链 + 弱引用**：`Session::authenticate` 在认证完成前不调 `read_first()`，且传给 `AuthService` 的回调只捕获 `weak_from_this()`；
  2. **回到专属 `strand_` 串行检查状态**：所有完成回调都 `asio::post` 回 `Session::strand_`，调用 `auth_live()` 检查 `state_ == State::open && gate_ == Gate::accepting && !uid_`；
  3. **非阻塞 `poll(POLLRDHUP)` 穿透粘包识破 `FIN`**：由于读链已暂停，Asio 此时没有挂起的 `async_read` 去感知对端 `EOF`；`auth_live()` 执行零等待 `::poll(&fd, 1, 0)` 监听 `POLLRDHUP`，只要对端发了 `FIN`（无论是 `close()` 还是 `SHUT_WR` 半关闭，哪怕内核接收缓冲区里还积压着粘包的下一帧数据），`poll` 都会立刻返回非 `0`，当场 `close()` 放弃结果，`directory_->bind_user` 根本不会被调用！
- **深入解释**：如果图省事做成“先调 `bind_user` 发回包，等恢复 `read_first()` 读到 `EOF` 再 `remove`”，那么在 `bind_user` 到 `read_first` 回调之间的时间窗内，`SessionDirectory::snapshot(uid)` 里就会出现一个已经挂断的僵尸连接，`logins()` 统计也会虚增。而如果不用 `POLLRDHUP` 改用 `recv(MSG_PEEK)`，当客户端粘包发了 `[LOGIN][脏帧]` 后立即 `close()` 时，`MSG_PEEK` 会窥探到 `[脏帧]` 的首字节而误以为连接还活着！
- **源码/测试证据**：[session.cpp](../../src/net/session.cpp#L126-L166)、[session_test.cpp](../../tests/auth/session_test.cpp#L118-L157)（覆盖全关、`shutdown_send` 半关及 `[REGISTER][LOGIN]` 粘包关闭，断言 `directory->logins()` 零增量且不建号）；独立审核反例 `CE1b`（额外验证 `[LOGIN][PING]` 粘包**保持打开**时 `poll(POLLRDHUP)` 返回 `0` 不误杀正常连接）。
- **下一层追问与边界**：如果 `::poll(&fd, 1, 0)` 恰好被进程信号打断返回 `-1` 且 `errno == EINTR` 会怎样？当前 `!= 0` 判断会走 fail-closed 直接 `close()` 断开该连接——绝不会误绑定身份，但极低概率下可能多断一次连接，若追求更平滑可在 `EINTR` 时循环重试一次（见审核报告 R2 / O2）。

### Q6（项目追问）：未知账号查不到记录时，为什么 `PasswordHasher::verify` 还要白白算一次 60ms 的 `hash(input)`？遇到恶意流量刷未知账号把 CPU 堵死怎么办？

- **30 秒参考回答**：算一次同档 `hash(input)` 是为了消除**时间侧信道（用户名枚举）**——否则攻击者测一下响应时间是 `0.5 ms` 还是 `60 ms`，就能批量扫出系统里哪些用户名已经注册。至于恶意并发刷请求，靠的是外层的**有界背压**：`CpuPool(2, 8)` 最多只允许 8 个哈希在途（2 运行 + 6 排队），超出部分立刻以微秒级开销返回 `ERROR BUSY`；再加上 `Listener` 原有的 `max_connections = 512`、`accept_per_sec = 128` 以及单连接串行（一条连接同一时刻只能挂起 1 个认证请求），攻击者既摸不出用户名是否存在，也打不崩节点的内存和事件循环。
- **深入解释**：结合 `Request::start()` 的顺序还能看到一个精细优化：虽然未知账号最终也要算一次哈希，但如果查库阶段连接池就已经 `BUSY` 或客户端在查库期间已经断开了（`!self->live()`），请求会在进入 `CpuPool` 之前直接中止，不浪费 CPU 额度。
- **源码/测试证据**：[auth_service.cpp](../../src/auth/auth_service.cpp#L51-L58) 与 [第 81–88 行](../../src/auth/auth_service.cpp#L81-L88)、[listener.cpp](../../src/net/listener.cpp#L44-L55)。
- **下一层追问与边界**：这种同档空算能做到数学上的严格常数时间（Constant-Time）吗？不能做到微秒级严格常数时间（因为已知账号多一次小字段拷贝与 `needs_rehash` 检查，且注册与登录的 DB 路径不同），但它把原本差两个数量级（`0.5 ms` vs `60 ms`）的显著侧信道压缩到了同一 Argon2id 档位噪声范围内，工程性价比最高。

### Q7（异步生命周期追问）：当 `relay-server --auth 1` 正在处理并发哈希和数据库查询时收到 `SIGTERM`，进程是如何保证既不卡死、也不发生悬空引用（Use-After-Free）且 `bytes=0` 退出的？

- **30 秒参考回答**：按**“停接入与池 → `work_guard` 护航排空 `io_context` → `join` I/O 线程 → 成员逆序析构 `CpuPool::join()`”**四步收敛：
  1. `signals_` 收到 `SIGTERM`，调用 `listener_->stop()`（关 `acceptor`，对现有 `Session` 调 `drain()`）和 `auth_->runtime.stop()`（`pool.cancel()` 取消待租借队列）；
  2. 正在 `CpuPool` 中计算的闭包持有 `asio::make_work_guard(executor)`，阻止 `io_.run()` 在 CPU 线程投递回调前提前返回；当回调回到 `Session::strand_` 时，发现会话已关闭，`auth_live()` 返回 `false` 直接丢弃，`Frame` 共享指针析构将双层 `ByteBudget` 归零；
  3. 所有异步操作与 `work_guard` 归零后，`io_.run()` 自然退出，主线程 `join` 全部 I/O 工作线程；
  4. `ServerApp` 按成员声明逆序析构：先销毁 `listener_`、`directory_`，再销毁 `auth_`（内部先 `~CpuPool()` 执行 `pool_.join()`，再销毁 `users` 和 `runtime`），最后销毁 `io_`。
- **源码/测试证据**：[main.cpp](../../src/app/main.cpp#L80-L130)、[auth_service.cpp](../../src/auth/auth_service.cpp#L17-L21) 与 [第 92 行](../../src/auth/auth_service.cpp#L92)；独立审核反例 `CE4`（33 连接并发、CPU 哈希与 DB 租借同时在途时发 `SIGTERM`，ASan+UBSan 与 `setarch -R` TSan 均在 ~`260–287 ms` 内退出 `0`，`active=0 bytes=0`）。
- **下一层追问与边界**：如果 `ServerApp` 把 `std::unique_ptr<LabAuth> auth_` 声明在 `boost::asio::io_context io_` **前面**会出什么事故？C++ 按声明逆序析构时就会**先销毁 `io_`，后销毁 `auth_`（`CpuPool`）**！如果在异常退出路径（`io_.stop()`）下 `CpuPool` 线程还在执行 `asio::post(self->executor, ...)` 或析构 `executor_work_guard`，它访问的就是**已经析构的 `io_context`**，立刻触发 Use-After-Free 崩溃！

## 4　现场手写或画图

### 题 1（手写核心并发组件）：手写有界 `CpuPool::submit` 及带 `weak_ptr` + `work_guard` + 口令清零的异步投递

- **输入前提**：给定 `std::atomic<unsigned> pending_{0}`、`const unsigned capacity_`、`boost::asio::thread_pool pool_`，以及会话 `strand_`、`std::weak_ptr<Session> weak`、口令副本 `std::string password`。
- **要求**：
  1. 写出 `bool submit(std::function<void()> work)`，要求无互斥锁、在 `post` 前严格限制在途总数为 `capacity_`，且 `post` 抛异常时不泄漏配额；
  2. 写出向 `submit` 提交哈希计算并回到 `strand_` 交付结果的最小闭包骨架（约 20–25 行），确保 `io_context` 不会提前退出、明文口令用完即擦除、会话断开时不误交付。
- **失败判据**：在工作线程进入 lambda 后才 `++pending_`（无法限制排队队列）；用 `if (pending_ < capacity_) ++pending_;` 非原子判断导致并发超卖；忘记捕获 `make_work_guard(strand_)`；在 CPU 线程直接调用 `weak.lock()->auth_result(...)` 跨线程读写 `Session` 非原子成员而未 `post` 回 `strand_`；忘记 `sodium_memzero` 或在 `post` 失败时忘记 `--pending_`。
- **参考解答**：对照 [M04.md](M04.md) 第 4 节“关键代码 1 & 2”及 [auth_service.cpp](../../src/auth/auth_service.cpp#L23-L110)。
- **本人答案**：待本人遮住源码独立手写，另存至 `docs/learning/M04-personal.md`。

### 题 2（画图 + 手写，来自 M04 任务卡）：同账号双终端登录与旧连接关闭的目录管理

- **输入前提**：账号 `alice`（`uid = 7`）先后在终端旧连接（`id = 1`）和终端新连接（`id = 2`）完成 `LOGIN`，随后旧连接断开，同时连接 `id = 3` 在 `LOGIN` 排队期间发 `FIN` 后迟到返回。
- **要求**：
  1. 画出 `Listener`、`Session(1/2/3)`、`SessionDirectory` 在上述四步中的状态变化时序图；
  2. 手写 `SessionDirectory` 的 `Entry` 结构及 `bind_user(id, uid)`、`remove(id)`、`snapshot(uid)` 核心代码（约 30 行），禁止在持锁期间调用 `Session` 的业务方法。
- **失败判据**：用 `uid` 作为 `unordered_map` 的唯一 key；`bind_user` 允许对已绑定连接二次改写 `uid` 或允许 `uid <= 0`；`snapshot` 在持有 `mutex_` 时直接执行网络发送（违反锁外 `lock()` 再 `post` 原则）；迟到连接 `id = 3` 在 `remove(3)` 后还能重新插入目录。
- **参考解答**：对照 [session_directory.hpp](../../src/net/session_directory.hpp#L55-L65) 与 [session_directory.cpp](../../src/net/session_directory.cpp#L5-L41)。注意 `bind_user` 通过 `auto it = sessions_.find(id); if (it == sessions_.end() || uid <= 0 || it->second.uid || it->second.session.expired()) return false;` 一行同时拦截了已移除连接（防僵尸复活）、非法 `uid`、重复绑定和过期弱引用！
- **本人答案**：待本人独立作答并另存至 `docs/learning/M04-personal.md`。

## 5　复习安排

- **当天**：精读 [M04.md](M04.md)，按 [M04 手册](../testing/M04.md) 亲自操作一次 M04-B 三终端实验并运行容器内只读 SQL 核对，脱稿口述 90 秒项目参考稿。
- **第 3 天**：合上源码重画“`REGISTER` vs `LOGIN` 两阶段跨线程时序图”，独立手写 `CpuPool::submit` 与 `SessionDirectory::bind_user` / `snapshot`。
- **第 7 天**：按 Q1–Q7 逐题自测追问，重点讲清“为什么 `UNKNOWN` 后要用 `LOGIN` 核对而不能把 `NAME_TAKEN` 当成功”以及“`poll(POLLRDHUP)` 如何解决暂停读链下的粘包 + `FIN` 检测”。
- **记录位置**：本人原答、复测体会、错题订正与经本人确认后的简历要点另存至 `docs/learning/M04-personal.md`（不直接改动本审核归档文件）。
