# M08 面试复习资料（审核后）

- **模块**：M08（好友关系与权限）
- **最终 PASS 候选（完整 Git 哈希）**：`b16fcaebac4c1075e85a49a4ff5b6536206e1183`
- **独立审核报告**：[M08-r2.md](../review/M08-r2.md)（裁决 `PASS`）
- **实测范围说明**：四预设全量回归（Debug `47/47`、Release `46/46`、ASan `47/47`、进程级 `setarch -R` TSan `47/47`）与独立反例 `CE-R2a`/`CE-R2b` 已实测通过；**不含**好友 `COMMIT` 回包丢失注入（M10）、高并发 P99 基准（M11）与本人 M08-B 验收记录。

## 1　一页速记

- **解决的问题**：实现严格单行双向好友关系、基于原始申请人的接受授权、按对方 `uid` 数值升序的双向分页，并在复审返修中根治 MySQL DML 超时后的 +1 协议包错位缺陷（**D1**）。
- **核心设计**：`(lo, hi)` 复合主键 + `CHECK (lo > 0 AND lo < hi)` + 反向联合索引 `(hi, lo)`；申请用 `INSERT ... ON DUPLICATE KEY UPDATE requested_by=requested_by` 主键仲裁；接受先 `SELECT ... FOR UPDATE` 再条件 `UPDATE`；列表用 `UNION ALL` 两段各走 `range` 索引合并；会话层复用 `Session::authenticated_request()` 双层预算预留与 `strand` 串行。
- **关键 API**：`FriendService::start()`、`Statement::bind().require()`、`Transaction::fail()` / `close_and_finish()`（`lease_->async_close(cancel_after(200ms))`）。
- **常见坑**：① 存两行对称记录易产生单边不一致与死锁；② 按字符串排序导致 `"10" < "2"`；③ 只测 `SELECT` 锁超时会漏检 DML 迟到 OK 包导致的连接池永久错位；④ `ssl_mode::require` 下无超时的 `async_close()` 会卡在 `async_ssl_shutdown()`；⑤ `rollback_confirmed == false` 时不能把缺行校验失败误判为 `NOT_FOUND`。
- **30 秒讲述参考稿（待本人确认修改，勿直接当作本人实操经历）**：
  > “在 RelayIM 的 M08 好友模块里，我把无序好友关系规范化成 `(lo, hi)`（`lo < hi`）单行存储在 MySQL 8.4 中，配合反向索引 `(hi, lo)` 和 `UNION ALL` 实现双方向 `range` 索引分页，用 `INSERT ... ON DUPLICATE KEY UPDATE` 做并发申请主键仲裁，用 `FOR UPDATE` + 条件更新严格限制只有原接收方能通过。审核阶段我们还捕获并修复了一个存储层 P1 缺陷：DML 锁等待超时后未主动关连接会导致池内 `COM_RESET_CONNECTION` 误吞迟到 OK 包产生永久 +1 包错位，最终通过前置 `!can_rollback` 分支和 TLS 下 `cancel_after(200ms)` 的 `async_close()` 彻底解决。”
- **90 秒讲述参考稿（待本人确认）**：
  > 在 30 秒基础上依次展开三点：① **数据与并发**：`CHECK` 约束（含 `CAST(state AS BINARY)`）防止非法大小写/尾空格；`std::minmax` 避免反向并发死锁与双写不一致；`friend_C` 覆盖 20 轮双向并发与 10 轮申请/接受交错。② **权限与分页**：`uid_` 严格来自已认证会话，`CommandParser` 拒绝重复键与身份注入；两段 `UNION ALL` 各取 `limit+1` 按数值升序合并。③ **D1 复盘与验证**：解释为什么 `SELECT` 锁超时偶然暴露协议错而掩盖了 DML 迟到 OK 包，为什么 TLS 下 `async_close` 需要 `200ms` 短超时，以及如何通过 `db_transaction`、`friend_recovery` 和 4 路并发 + 阻塞 `SIGTERM` 的反例在四套预设下闭环验证。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|复合主键与反向联合索引|B+Tree 按主键最左前缀有序，`(lo, hi)` 只能加速 `lo=?`；查询 `hi=?` 需建 `(hi, lo)` 覆盖/范围索引|[005_friendships.sql](../../db/migrations/005_friendships.sql) 的 `PRIMARY KEY (lo, hi)` 与 `idx_friendships_hi_lo (hi, lo)`|用 `OR` 写单表查询导致全表扫描或索引合并退化|
|InnoDB `CHECK` 与尾空格语义|`VARCHAR` 默认非二进制排序规则下比较忽略大小写和尾空格，且超长尾空格按 SQL 标准可能被截断|[005_friendships.sql](../../db/migrations/005_friendships.sql) 用 `ascii_bin` + `CAST(state AS BINARY) IN ('pending', 'accepted')`|去掉 `CAST(... AS BINARY)` 后 `'pending '` 等非法值可能绕过约束|
|`INSERT ... ODKU` 锁与幂等|主键冲突时仍对目标行加 X 锁，`requested_by=requested_by` 保持原申请人与状态不变|[friend_service.cpp](../../src/friends/friend_service.cpp#L41-L45)|先 `SELECT` 再 `INSERT` 在并发下易触发 1062 或幻读竞态，且无法保护反向申请顺序|
|Keyset 分页与数值序|按唯一键 `> after LIMIT limit+1` 避免 `OFFSET` 深翻页开销与重复/漏行；ID 须数值比较|[friend_service.cpp](../../src/friends/friend_service.cpp#L25-L34) 与 [schema.cpp](../../tests/friends/schema.cpp)|用字典序比较字符串 ID 会出现 `"11" < "2"`；返回空页却置 `more=true` 会死循环|
|认证（AuthN）与授权（AuthZ）分离|AuthN 证明“你是谁”（会话 `uid_`），AuthZ 决定“你能对哪个对象做什么”（`requested_by == peer`）|[session.cpp](../../src/net/session.cpp#L134-L155)、[command_parser.cpp](../../src/protocol/command_parser.cpp#L137-L152)、[friend_service.cpp](../../src/friends/friend_service.cpp#L109-L122)|信任请求体传的 `uid`/`sender_id` 会造成严重越权（伪造身份申请或通过）|
|MySQL 半双工协议错位与 TLS 关闭|客户端超时取消读不会中止服务端 SQL，未关连接复用会令迟到 OK 包与后续重置/查询响应错位；TLS `close_notify` 依赖对端配合|[transaction.cpp](../../src/storage/transaction.cpp#L98-L130) 与 Boost `1.92.0` `quit_connection`/`close_connection`|超时后直接归还连接池造成永久 +1 错位；TLS 下无超时 `async_close()` 在服务端持锁时最长挂起 50s|

## 3　面试官常见提问及追问

### Q1（基础）：为什么好友关系只存一行 `(lo, hi)`，而不存两行 `(uid, peer)`？

- **30 秒回答**：单行配 `lo < hi` 约束从数据库层面保证两人之间只有一个事实源，彻底消除双行状态不一致和相反顺序加锁死锁；查询双向关系只需再建一个反向联合索引 `(hi, lo)` 并用 `UNION ALL` 合并。
- **深入解释**：若存两行，接受申请时必须同时更新 `(A, B)` 和 `(B, A)`，一旦并发或异常只改一半就会出现“甲看已通过、乙看待处理”。单行配合 `std::minmax(uid, cmd.peer)` 把任意双向操作收敛到同一主键行上加锁。查询时首段 `WHERE lo=? AND hi>? ORDER BY hi LIMIT ?` 走 `PRIMARY`，次段 `WHERE hi=? AND lo>? ORDER BY lo LIMIT ?` 走 `idx_friendships_hi_lo`，由于 `lo < hi` 两段严格不相交，外层合并最多 `2 * (limit + 1) <= 102` 行。
- **源码 / 测试证据**：[005_friendships.sql](../../db/migrations/005_friendships.sql)、[friend_service.cpp](../../src/friends/friend_service.cpp#L25-L34)；`EXPLAIN` 确认两段均为 `range`、`key_len=16`；`friend_schema` 覆盖 5 项 `CHECK` + 外键 + 重复键。
- **下一层追问与边界**：为什么 `FRIEND_LIST` 跨页不承诺快照一致？如果在翻页期间有人插入一个小于当前 `after` 的新好友，按 `storage.md` / `protocol.md` 客户端需从 `"0"` 重新刷新。

### Q2（基础）：好友授权和发送身份认证有什么区别？在代码里怎么分别落地？

- **30 秒回答**：身份认证回答“连接背后是谁”，由 `LOGIN` 绑定到服务端私有成员 `Session::uid_`；好友授权回答“当前账号有没有资格接受这条关系”，由 `FriendService` 在事务内锁行核对 `requested_by == cmd.peer`。
- **深入解释**：`CommandParser` 严格使用字段白名单和对象长度校验（`object.size() == 4` 或 `5`）并拒绝转义重复键，任何请求携带 `uid`/`sender_id`/`requested_by` 均直接 `BAD_REQUEST`。进入 `Session::authenticated_request()` 后只传递会话 `uid_`。业务层在 `FRIEND_ACCEPT` 中先 `SELECT requested_by, state FROM friendships WHERE lo=? AND hi=? FOR UPDATE`，确认 `owner == cmd.peer`（否则返回 `FORBIDDEN`）以及第三人无关系（返回 `NOT_FOUND`）。同时非好友私聊 `SEND_DM` 仍被允许——发送消息只校验目标存在与非自发，不要求好友关系。
- **源码 / 测试证据**：[command_parser.cpp](../../src/protocol/command_parser.cpp#L137-L152)、[session.cpp](../../src/net/session.cpp#L134-L159)、[friend_service.cpp](../../src/friends/friend_service.cpp#L47-L53)；`friend_validation` 与 `friend_A` 覆盖。
- **下一层追问与边界**：如果原申请人在关系已经 `accepted` 后再次调用 `FRIEND_ACCEPT` 会怎样？按契约仍返回 `FORBIDDEN`，因为授权判定的是原始 `requested_by`。

### Q3（项目追问）：讲讲你在 M08 遇到最难查的 Bug（D1：锁超时后的 +1 协议包错位）？

- **30 秒回答**：`FRIEND_REQUEST` 的 `INSERT ... ODKU` 遇行锁阻塞超过 4s 客户端超时后，连接池没关闭旧 socket 就发 `COM_RESET_CONNECTION`，若锁在 10s 内释放，服务端迟到的 OK 包会被重置命令误吞，真正的重置 OK 包留在缓冲里，导致该连接永久 +1 协议包错位，波及同节点全部 6 类命令。
- **深入解释**：① 为什么 `cancel_at` 不能取消服务端 SQL？它只取消客户端 socket 的 `async_read_some`。② 为什么之前 `SELECT ... FOR UPDATE` 锁超时测试没抓到？因为 `SELECT` 返回的是结果集包而不是 `0x00` OK 包，意外触发 `deserialize_ok` 报协议错而重连。③ 为什么修复时 `if (!can_rollback)` 必须放在 `if (!active_)` 前？覆盖 `SET SESSION` / `START TRANSACTION` / 业务 SQL / `COMMIT` 任意阶段超时。④ 为什么 `lease_->async_close()` 必须包 `asio::cancel_after(200ms)`？因为开启 `ssl_mode::require` 时，无超时关闭会卡在 `async_ssl_shutdown()` 等待仍阻塞于 InnoDB 的 MySQL 发 `close_notify`（最长 50s）。
- **源码 / 测试证据**：[transaction.cpp](../../src/storage/transaction.cpp#L92-L130)、[M08-r1.md](../review/M08-r1.md)、[M08-r2.md](../review/M08-r2.md)；`db_transaction`（`locked_dml` + `DelayProxy`）、`friend_recovery` 与 `CE-R2a`（4 路并发超时 + 15s 锁下 `SIGTERM` 3.35s 排空）全部实证。
- **下一层追问与边界**：为什么 `quit_connection_algo` 在 `200ms` 超时取消后连接池仍能可靠重连？核对 Boost `1.92.0` 源码确认：`st.status` 在发 `COM_QUIT` 前已同步置为 `not_connected`，`close_connection_algo` 随后仍同步执行 `shutdown_both + close`，归还租约后 `run_pipeline` 立刻以 `not_connected` 转入重连。

### Q4（项目追问）：为什么 `ROLLBACK` 失败时不能返回 `NOT_FOUND`？`UNKNOWN` 又用在什么时候？

- **30 秒回答**：`NOT_FOUND` 是不可重试的确定业务结论，只有在缺行校验失败且**回滚已收到服务端确认**（`tx.check_failed && tx.rollback_confirmed`）时才能返回；如果 `ROLLBACK` 本身超时或致命失败，必须断连并返回可重试 `TEMPORARY`。`UNKNOWN` 则专用于 `COMMIT` 阶段出错、事务结果无法确定的写操作。
- **深入解释**：如果 `ROLLBACK` 遇 `2s` 超时，`rollback_confirmed` 为 `false`，且连接可能处于脏状态或协议错位；若此时误判 `NOT_FOUND` 会误导客户端放弃重试。而在 `COMMIT` 已发出后断连/超时，服务端可能已经落盘也可能回滚，标记 `DbStatus::unknown` 并回 `ERROR UNKNOWN (retryable=true)`，引导客户端以原业务键幂等重试或查询核实。
- **源码 / 测试证据**：[transaction.cpp](../../src/storage/transaction.cpp#L47-L51)、[transaction.cpp](../../src/storage/transaction.cpp#L107-L118)、[friend_service.cpp](../../src/friends/friend_service.cpp#L87-L94)；独立反例 `CE-R2b` 延迟 Turn 4（`ROLLBACK`）`2350ms` 验证返回 `TEMPORARY(retryable=true)` 且重建连接 `cid=410->412`。
- **下一层追问与边界**：对 `FRIEND_LIST` 来说，即使发生 `DbStatus::unknown` 也不回 `UNKNOWN` 而是回 `TEMPORARY`，因为只读查询无副作用。

### Q5（设计取舍）：原申请人越权 `FRIEND_ACCEPT` 为什么仍然执行了 0 行 `UPDATE` 和 `COMMIT`（R2）？

- **30 秒回答**：这是遵循契约和保护 M03 `Transaction` 抽象的取舍：`Transaction::finish()` 只在 `COMMIT` 确认后才交付 `results`，提前在 `Statement::require` 中止会清空结果集，导致无法区分 `NOT_FOUND`（缺行）和 `FORBIDDEN`（有行但你是申请人）。
- **深入解释**：若强行提前返回，就必须在 `Statement::require` 里引入额外的可变侧信道变量（例如外部 `bool` 标志位）传递锁读结果，反而破坏事务状态机封装。当前 0 行条件 `UPDATE` 不修改任何数据行；万一恰在 0 行 `COMMIT` 断连返回 `UNKNOWN`，客户端重试会收敛到 `FORBIDDEN`。
- **源码 / 测试证据**：[friend_service.cpp](../../src/friends/friend_service.cpp#L47-L53)、[friend_service.cpp](../../src/friends/friend_service.cpp#L109-L122)、[M08-r1-reply.md](../review/M08-r1-reply.md)。

## 4　现场手写或画图

### 练习 A：手写单行好友表 DDL 与双向分页 SQL

- **前提**：MySQL `8.4`，`users(uid BIGINT PRIMARY KEY)`，每对好友至多一行，只允许 `pending`/`accepted` 且 `requested_by` 为两端之一，支持按对方 `uid` 数值升序翻页。
- **要求**：写出建表 DDL（含主键、反向索引、外键、`CHECK`）和 `FRIEND_LIST` 分页查询，说明每个 `LIMIT` 为什么都是 `limit+1`。
- **失败判据**：漏掉 `lo < hi` 约束、漏掉 `idx_friendships_hi_lo`、用 `OR` 扫描、忘记 `CAST(state AS BINARY)`、或者游标用 `>=` 导致重复行。
- **本人解答**：*（待本人遮住参考答案独立完成后填写至 `docs/learning/M08-personal.md`）*
- **参考解答**：见 [005_friendships.sql](../../db/migrations/005_friendships.sql) 与 [storage.md](../../contracts/storage.md#m08-单行好友关系)。

### 练习 B：画出 `Transaction::fail()` 在超时 + TLS 下的状态机

- **前提**：`ssl_mode::require`，`isolation`、`begin`、`statement`、`commit` 共用 `4s` `cancel_at`，`ROLLBACK` 独立 `2s` `cancel_at`。
- **要求**：标出 `!can_rollback`、`!active_`、`ROLLBACK` 回调致命错误三条出口，解释为什么 `async_close()` 需要 `cancel_after(200ms)`。
- **失败判据**：把 `!active_` 写在 `!can_rollback` 前面；遗漏 `ROLLBACK` 超时后的断连分支；忘记 `rollback_confirmed = false`。
- **参考解答**：见 [M08.md 第 3.2 节](M08.md#32-transactionfail-故障恢复与-d1-修复流程)。

## 5　复习安排

- **当天（Day 1）**：用 90 秒口述完“单行设计 + `UNION ALL` 分页 + D1 +1 包错位与 TLS `200ms` 关闭”。
- **第三天（Day 3）**：遮住答案，在纸上重画 `Transaction::fail()` 流程图并写出 `005_friendships.sql` 与分页 SQL。
- **第七天（Day 7）**：围绕 Q1–Q5 一次一题追问。个人原答、错误修正和最终可验证简历表述待本人复测后另存 `docs/learning/M08-personal.md`。
