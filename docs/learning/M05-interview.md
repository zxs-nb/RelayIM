# M05 面试复习资料（审核后）

- **模块**：M05（私聊提交与幂等）
- **最终 PASS 候选完整哈希**：`d8b5a77ca090bb99381461518503d194a492e408`（分支 `feat/m05-direct-message`，基线 `7dd1660db5e9ac0ef7b4ab0696e981e53bf5afe0`）
- **审核报告**：[M05-r1.md](../review/M05-r1.md)（裁决：`PASS`，0 项确认缺陷）
- **实测范围与限制**：覆盖 MySQL `8.4.13`（`relayim_m05`，`127.0.0.1:33326`）下 `messages` / `inbox` 迁移、单租约 5 步事务、20 路同键/热点并发、`dm_test_server` 提交前后 `SIGSTOP` 崩溃屏障、独立反例 `CE1`（TLS 代理丢弃 `COMMIT` 响应恢复 `UNKNOWN -> STORED`）与 `CE2`（真实 InnoDB `1213` 死锁重试与上限耗尽）。**不包含**收件箱同步（M06）、跨节点 Redis 通知（M07）、好友（M08）、群聊（M09）、磁盘介质损坏恢复与容量压测（M11）。以下项目讲述稿为**参考材料**，个人实际经历与简历表述须本人复测确认后使用。

## 1　一页速记

- **解决的问题**：保证私聊请求在网络重传、并发点击、节点断连甚至 `COMMIT` 回程丢包时，同一 `(sender_id, cid)` 最多只落库一次、消息与收件箱同事务原子提交、每位收件人拥有连续递增的 `seq` 游标，且支持客户端基于原键安全恢复。
- **真实设计**：
  1. **传输 ID 与业务键分离**：每次网络尝试生成新 `rid`，每条私聊意图生成稳定 UUID v4 `cid` 并先提交进客户端 SQLite（`PRAGMA synchronous=FULL`）。
  2. **数据库唯一索引仲裁 + 回滚后复查**：`uq_messages_sender_cid (sender_id, cid)` 裁决并发；`SendMessage` 先预读主库（历史键优先于自发判断），未命中时开启 5 步事务，只有 `statement_index == 1`（`messages` 插入）的 `er_dup_entry` 在 `rollback_confirmed` 后触发主库复查；`inbox` 约束冲突绝不误判为成功。
  3. **按收件人行锁分配连续 `seq`**：同一租约顺序执行 `SELECT users` → `INSERT messages` → `SELECT inbox_head FOR UPDATE` → `UPDATE inbox_head + 1` → `INSERT inbox SELECT uid, last_seq, LAST_INSERT_ID()`，任一步失败或 `Statement::require` 断言失败即整笔回滚。
  4. **严格语义分类与故障隔离**：`COMMIT` 报错返回可重试 `UNKNOWN`；死锁 / 锁等待超时回滚确认后最多再试 2 次；提交前后 `SIGSTOP` 屏障仅编入 Debug 的独立 `dm_test_server`，Release 与 `relay-server` 零污染。
- **关键 API**：`CommandParser::parse`、`Statement::require(...) &&`、`SendMessage::start`、`MySqlMessageStore::{lookup, append}`、`Session::{direct_message, message_result}`、`outbox::{enqueue, send}`。
- **常见坑**：用 `rid` 当 `cid` 导致断线重试插入重复消息；用全局自增 `mid` 当拉取游标导致慢事务提交后被跳读；先 `SELECT` 再 `INSERT` 不处理唯一键冲突；把 `inbox` 主键冲突也当成重复键重试成功；用 C 字符串比较 `body` 导致嵌 `\0` 后内容变异漏报冲突；把 `COMMIT` 断连映射为“失败已回滚”或“成功”。
- **证据边界**：独立目录 `debug` / `asan` / `setarch -R tsan` 各 M05 `7/7`、全量 `31/31`，`release` `6/6`、`30/30`，Debug 集成 5 轮重复 `15/15`；独立反例 `CE1`–`CE5` 全部退出 `0`。

### 30 秒项目讲述（参考稿，个人经历待确认）

> RelayIM 的 M05 实现了可靠私聊提交与幂等。客户端先在 SQLite（`synchronous=FULL`）持久化业务键 `cid` 再发包，每次重试换新 `rid`；服务端用 MySQL 唯一索引 `(sender_id, cid)` 仲裁并发，在同一物理租约 `READ COMMITTED` 事务内完成目标校验、写 `messages`、锁 `inbox_head` 分配连续 `seq` 并写 `inbox`。我们显式区分了 `COMMIT` 结果 `UNKNOWN` 与明确回滚，并用独立 TLS 代理断包和 `dm_test_server` 提交前后 `SIGSTOP` 屏障验证了无重复、无空洞和原 `mid` 恢复。

### 90 秒项目讲述（参考稿，个人经历待确认）

> M05 围绕“写一次、可重试、不跳读”解决了私聊投递的四个核心难点。第一是**幂等键与载荷校验**：我们将单次传输的 `rid` 和业务意图 UUID v4 `cid` 彻底解耦，客户端本地事务提交后才写 socket，服务端在主库按 `uq_messages_sender_cid` 比对 `kind`、`target_id` 和原始二进制字节（用 `as_blob()` 覆盖嵌 `\0` 和尾空格），并发冲突由唯一索引仲裁，且严格限定只有 `messages` 插入步的 `1062` 在确认回滚后才回查主库，防止 `inbox` 约束冲突误判为成功。第二是**避免全局 `mid` 跳读**：事务中通过 `SELECT last_seq FROM inbox_head WHERE uid=? FOR UPDATE` 按收件人串行递增 `seq`，再用同租约的 `INSERT ... SELECT uid, last_seq, LAST_INSERT_ID()` 写入 `inbox`，回滚时序号与收件箱行一起撤销，20 路热点并发实测 `seq` 连续无空洞。第三是**`UNKNOWN` 与死锁处理**：`COMMIT` 报错绝不当成回滚，而是返回可重试 `UNKNOWN` 交由客户端原键重试；针对真实 InnoDB `1213` 死锁，我们通过高 undo 权重事务构建了死锁环反例，实证回滚确认后有限重试 2 次并可在单次死锁后恢复、3 次后返回 `TEMPORARY` 且零残余。第四是**崩溃窗口与发布隔离**：只在 Debug 构建另编 `dm_test_server` 用 `SIGSTOP` 卡住提交前与提交后窗口，确认提交前退出无残余无序号空洞、提交后丢响应可找回原 `mid`，普通 `relay-server` 与 Release 完全不含故障开关。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|传输尝试 ID（`rid`）vs 幂等键（`cid`）|`rid` 标识单次 RPC 往返用于响应匹配，寿命仅一次连接尝试；`cid` 标识一次用户发送意图，跨断线与重试不变|[outbox.py](../../clients/cli/outbox.py#L29-L79)；[command_parser.cpp](../../src/protocol/command_parser.cpp#L86-L154)|直接拿 `rid` 当幂等键，断线重试换新 `rid` 会写入两条消息；或复用 `rid` 导致客户端错配迟到响应|
|唯一索引仲裁与 TOCTOU 竞态|应用层“先查不存在再插”在并发下存在时间窗口，`READ COMMITTED` 下必须靠 `UNIQUE KEY` 原子裁决|[003_messages.sql](../../db/migrations/003_messages.sql) `uq_messages_sender_cid`；[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L88-L95)|依赖应用层 `SELECT` 判重，并发请求双双穿透插入重复记录；或盲目把所有 `1062` 都当幂等成功|
|全局自增 `mid` 跳读 vs 每收件人连续 `seq`|InnoDB 自增 ID 按语句分配不按提交顺序生效，乱序提交会令游标跳过慢事务记录；按收件人锁头行分配 `seq` 串行化可见顺序|[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L68-L80)；[03-delivery.md](../03-delivery.md)|直接用 `WHERE mid > ?` 拉取收件箱，导致先分配但后提交的 `mid=41` 被永久遗漏|
|会话级 `LAST_INSERT_ID()` 与原子回滚|`LAST_INSERT_ID()` 保存在单条物理连接上下文，跨连接无效；`AUTO_INCREMENT` 分配后即使回滚也允许跳号|[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L75-L80)；[transaction.cpp](../../src/storage/transaction.cpp#L85-L116)|分两条连接租约插入 `messages` 与 `inbox` 导致 `mid` 串号或部分落盘|
|事务结果未知（`UNKNOWN`）与客户端闭环|`COMMIT` 已发出但响应丢失时，客户端和服务端节点均无法单方面断定是否落盘，只能保留原键重试|[transaction.cpp](../../src/storage/transaction.cpp#L41-L48)；`CE1` 透明代理断包实验|把 `COMMIT` 断连返回 `FAILED` 引导客户端换新 `cid` 重发（重复消息），或直接报 `STORED`（假确认丢消息）|
|InnoDB 死锁（`1213`）、覆盖索引与 C++17 值约束|死锁检测器回滚 undo 权重较小的事务；优化器可能在小表选中覆盖二级索引并伴随 `filesort`；`from_chars` / `&&` 限定符提升边界安全性|[send_message.cpp](../../src/message/send_message.cpp#L30-L33)；[transaction.hpp](../../src/storage/transaction.hpp#L34-L39)；`CE2a`/`CE2b`|收到 `1213` 不回滚确认直接无限重试导致重试风暴；误信 `EXPLAIN` 一定会选聚簇索引|

## 3　面试官常见提问及追问

### Q1（基础 / 任务卡首问）：为什么 `rid` 不能直接作 `cid`？

- **30 秒参考回答**：因为**传输尝试（`rid`）和业务意图（`cid`）的寿命完全不同**。`rid` 是单次请求-响应帧的匹配编号，每次重试（甚至重连后）都会重新生成；`cid` 是用户在点击“发送”那一刻生成的稳定 UUID v4，无论断线重连还是超时重试多少次都必须保持不变。如果拿 `rid` 当 `cid`，只要重试换了新 `rid`，服务端就会把同一句话当成两条新消息插进数据库。
- **深入解释**：在 `clients/cli/outbox.py` 中，`enqueue()` 为一条业务意图生成唯一 `cid` 并以 `synchronous=FULL` 写入 SQLite；`send()` 的重试循环内每一轮都调用 `rid = secrets.token_hex(8)` 生成新 `rid`。这样即使发生网络抖动、上一条响应迟到，客户端也能用 `reply.get("rid") != rid` 丢弃错配回包，同时用原 `cid` 确保服务端只创建一次消息。
- **源码/测试证据**：[outbox.py](../../clients/cli/outbox.py#L29-L65)、[contracts/protocol.md](../../contracts/protocol.md#L7-L10)；`dm_outbox` 与 M05-B 手测均断言两次 `STORED` 的 `rid` 不同而 `cid`、`mid` 相同。
- **下一层追问与边界**：反过来，如果每次重试都复用同一个 `rid` 行不行？不行——旧连接/管道里的迟到响应一旦到达，新尝试将无法区分回包对应的是上一次超时请求还是本次请求。

### Q2（核心设计）：为什么不能直接用 `messages` 表的自增主键 `mid` 作为收件箱拉取游标？按收件人加 `FOR UPDATE` 怎么解决的？

- **30 秒参考回答**：因为 MySQL 的 `AUTO_INCREMENT` 是语句执行时分配的，而事务提交顺序可能与分配顺序相反：如果事务甲先拿到 `mid=41` 但阻塞未提交，事务乙后拿到 `mid=42` 先提交，客户端此时拉取到 `42` 并把游标推进到 `42`；等事务甲提交 `41` 后，客户端下次查 `mid > 42` 就会**永久漏读 `41`**。M05 为每个收件人在 `inbox_head` 维护独立计数器，写入时在同一事务内 `SELECT last_seq FROM inbox_head WHERE uid=? FOR UPDATE` 加行锁并加一分配 `seq`，只有拿到锁的事务才能推进并提交，因此客户端按 `seq` 连续拉取绝不会跳读。
- **深入解释**：若甲先锁 B 的 `inbox_head`，乙必须等甲提交或回滚后才能拿下一个序号；若乙先拿到锁，乙进入 B 收件箱本来就更早。事务回滚时，`last_seq` 的修改和 `inbox` 行会同时撤销，序号仍然连续（`mid` 允许有空洞，`seq` 不允许）。
- **源码/测试证据**：[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L68-L80)、[03-delivery.md](../03-delivery.md)；`dm_tcp`（20 路热点并发 + 2 路复用/竞争后 `last_seq=23, count=23, min=1, max=23`）、`dm_crash`（`before` 提交前退出后重试 `seq` 仍为 `1`）。
- **下一层追问与边界**：这种方案的代价是什么？**热点收件人串行化**——所有人同时给同一个大 V 或大群（M09）发消息时都要排队争抢同一批 `inbox_head` 行锁，锁等待时间与持有时间随并发度和群人数线性上升。

### Q3（并发幂等）：20 个连接同时发同一个 `(sender_id, cid)` 时，数据库和 `SendMessage` 发生了什么？为什么不能把所有 `1062 er_dup_entry` 都当成幂等成功？

- **30 秒参考回答**：20 个请求预读 `lookup()` 时可能都看到 `absent`，接着并发进入 `append()` 执行 `INSERT INTO messages`；InnoDB 会通过唯一索引 `uq_messages_sender_cid` 的记录锁串行仲裁：1 个胜出提交并返回 `mid`，其余 19 个等待锁后收到 `1062 er_dup_entry`，`Transaction` 执行 `ROLLBACK` 并确认成功后，`SendMessage` 重新借连接调用 `lookup()` 读主库，比对载荷一致即返回胜者的同一个 `mid`，不一致则返回 `IDEMPOTENCY_CONFLICT`。不能把所有 `1062` 都当幂等成功，因为步骤 4 插入 `inbox` 时也可能撞上 `PRIMARY (uid, seq)` 或 `uq_inbox_uid_mid`，那是严重的序号/数据损坏错误，绝不是发送键重复！
- **深入解释**：在 `MySqlMessageStore::append()` 中，判定 `Status::duplicate` 同时要求四个条件：`tx.phase == TxPhase::statement`、`tx.rollback_confirmed == true`、`tx.statement_index == message`（步骤 1）以及 `ec == ServerError::er_dup_entry`。如果回查 `lookup()` 意外发现主库仍无此行（如冲突行来自极罕见异常状态），`Request::lookup(Status::temporary)` 会返回可重试 `TEMPORARY`，绝不编造成功。
- **源码/测试证据**：[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L85-L98)、[mysql_test.cpp](../../tests/message/mysql_test.cpp#L75-L83)（人为将 `last_seq` 回拨为 `0` 让步骤 4 撞 `inbox` 主键，断言整笔回滚且返回 `Status::temporary`）；`dm_tcp` A（`20/20` 同一 `mid`，以及 `10+10` 同键异载荷竞态）。
- **下一层追问与边界**：为什么 `dm_tcp` 里另一名发送者复用同一个 `cid` 可以成功？因为唯一索引是联合键 `(sender_id, cid)`，幂等作用域按发送者严格隔离，防止用户 A 碰撞或探测用户 B 的业务键。

### Q4（提交未知）：如果 `COMMIT` 已经落库但回包丢了（或服务端在提交后立刻崩溃），系统如何既不丢消息也不重发第二条？

- **30 秒参考回答**：服务端在 `Transaction::advance()` 中只要发现 `result_.phase == TxPhase::commit` 出错，立刻把结果标为 `DbStatus::unknown`（绝不映射为明确回滚），向客户端返回 `ERROR UNKNOWN (retryable=true)` 并归还异常租约由池销毁/重连；客户端 SQLite 依然保留原 `cid` 与 `state='pending'`，下一次用新 `rid`、原 `cid` 重发 `SEND_DM`，服务端查主库 `uq_messages_sender_cid` 直接命中已提交记录并返回**原来的 `mid`**。
- **深入解释**：M05 通过两条独立路径实证了该闭环：① `dm_crash` 使用 `dm_test_server` 在 `after` 屏障（`COMMIT` 确认后、通知会话前）`SIGSTOP` + `SIGKILL` 模拟进程宕机，重登 `retry` 找回同一 `mid`；② 独立审核反例 `CE1` 使用透明 TCP 代理在观测到库内已提交时强断 TLS `OK_Packet`（`SO_LINGER=0`），实证 `relay-server` 返回 `UNKNOWN` 且在同一客户端 TCP 连接上重试即恢复原 `mid`。
- **源码/测试证据**：[transaction.cpp](../../src/storage/transaction.cpp#L41-L48)、[outbox.py](../../clients/cli/outbox.py#L43-L79)；`dm_crash`、`CE1`（`debug` `1778`、`asan` `1803`、`tsan` `1828`）。
- **下一层追问与边界**：如果客户端本地在收到 `STORED` 后、更新 SQLite 前崩溃了怎么办？SQLite 行仍是 `pending`，重启后 `retry <cid>` 依然从服务端拿回原 `mid`，且更新 SQL 带条件 `WHERE account=? AND cid=? AND (mid IS NULL OR mid=?)` 保护已确认 `mid` 不可改写。

### Q5（状态机边界）：为什么 `SendMessage::Request` 要把 `lookup()` 放在 `sender == to`（自发 `FORBIDDEN`）前面？为什么 `append()` 返回 `not_found` 后还要回滚再查一次 `lookup()`？

- **30 秒参考回答**：为了保证**历史已提交键的幂等优先级高于业务拒绝**。① 若一个 `cid` 以前已经成功发给过用户 B，现在客户端误拿同一个 `cid` 发给自己，应该先查历史键并准确报告 `IDEMPOTENCY_CONFLICT`（而不是掩盖成 `FORBIDDEN`）；② 在并发或边界场景下，若 `append()` 的步骤 0（`SELECT users`）检查目标不存在返回 `not_found`，契约要求回滚后再次 `lookup()` 复查——万一恰逢另一笔同键事务已提交，应当返回已提交的 `STORED` 或载荷冲突 `IDEMPOTENCY_CONFLICT`，避免误导客户端以为这笔 `cid` 从未生效。
- **深入解释**：这种“拒绝前先核实已提交事实”是 [03-delivery.md](../03-delivery.md) 的核心可靠性原则（也将在 M09 群权限变更与重发竞争中继续沿用）。
- **源码/测试证据**：[send_message.cpp](../../src/message/send_message.cpp#L13-L37)、[service_test.cpp](../../tests/message/service_test.cpp#L47)（模拟 `reads={absent, conflict}, writes={not_found}` 断言最终返回 `conflict`）。
- **下一层追问与边界**：`lookup()` 目前复用 `async_transaction()` 有什么小缺点？会多出设置隔离级别、`START TRANSACTION`、`COMMIT` 三次网络往返，且极罕见只读 `COMMIT` 断连会被映射为 `UNKNOWN`（已在审核报告 `O2` / `R2` 中记录）。

### Q6（C++ 异步与二进制安全）：`SEND_DM` 执行数据库期间客户端断开或半关闭会发生什么？消息正文包含 `\0` 或 Boost.MySQL 占位符 `{}` 会不会出问题？

- **30 秒参考回答**：不会悬空崩溃，也不会截断或 SQL 注入。① `Session::direct_message()` 发起后暂停读链，只给异步回调传 `weak_from_this()` 与值拷贝参数；回调回到 `Session::strand_` 时复核 `self && state_ == State::open && gate_ == Gate::accepting && uid_ == uid`，已断开则丢弃回包，不撤销已提交事务；② `text` 经过 `CommandParser` 解码后全链路按长度处理（`mysql::blob` 参数化绑定插入、`as_blob()` + `string_view(data, size)` 比对），`{}`、`{0}` 与 `\0` 后任意字节都原样存取和比较。
- **深入解释**：若对端发完 `SEND_DM` 立即 `shutdown(SHUT_WR)`（半关闭），写端仍可正常打开，`gate_` 保持 `accepting`、`state_` 保持 `open`（因读链暂停尚未读到 `EOF`），因此客户端依然能完整收到 `STORED` 回包，直到下一轮 `read_first()` 才触发 `EOF` 排空关闭。
- **源码/测试证据**：[session.cpp](../../src/net/session.cpp#L126-L143)、[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L39-L66)；`CE3`（实证 `\0` 后尾字节篡改精确触发 `IDEMPOTENCY_CONFLICT`、1024 个 4 字节 emoji 4096 B 通过、4097 B 拒收、半关闭仍收 `STORED`）。
- **下一层追问与边界**：为什么 `Session::direct_message()` 在收到 `FORBIDDEN` 或 `IDEMPOTENCY_CONFLICT` 时不关闭连接，而收到 `"\u0074o"`（Unicode 转义重复键）时立刻关闭连接？按 [协议契约](../../contracts/protocol.md)，合法 JSON 的业务/字段错误返回 `ERROR` 后连接可继续；但解析结构异常、重复键、超深嵌套或非法帧长度代表对端破坏协议帧边界，必须断开防止状态错乱。

### Q7（性能与优化器追问）：实测中遇到真实 InnoDB `1213` 死锁怎么处理？`EXPLAIN` 检查 `inbox` 查询时为什么有时没选主键？

- **30 秒参考回答**：① 遇到 `er_lock_deadlock` 或 `er_lock_wait_timeout`，`MySqlMessageStore` 仅在确认 `ROLLBACK` 成功后返回 `Status::lock_retry`，`SendMessage::Request` 最多自动重试 2 次（共 3 次尝试），耗尽则返回 `TEMPORARY` 并把控制权交回客户端退避，避免节点内死循环重试风暴；② 在 `CE2a` 中对只有 23 行的热点收件人 `uid=71` 跑未来 M06 的 `inbox JOIN messages` 查询时，`messages` 精准命中 `eq_ref PRIMARY`，而 `inbox` 因数据量极小被 MySQL 优化器选中了覆盖二级索引 `uq_inbox_uid_mid (uid, mid)` 并附加 `Using filesort`。
- **深入解释**：二级索引 `uq_inbox_uid_mid` 的叶子节点隐式包含主键列 `(uid, seq)`，因此对 23 行小表只需扫描单索引页即可完成覆盖读取 + 内存排序。到了 M06 大收件箱压测时，需重点复查是否切换回 `PRIMARY (uid, seq)` range 扫描（避免大量行触发 `filesort`），必要时评估 `USE INDEX (PRIMARY)`（审核报告 `O1`）。
- **源码/测试证据**：[send_message.cpp](../../src/message/send_message.cpp#L30-L33)、[004_inbox.sql](../../db/migrations/004_inbox.sql)；`CE2a`、`CE2b`（1 次死锁 `STORED mid=2 seq=1`）、`CE2c`（3 次死锁 `TEMPORARY`、零残余）。
- **下一层追问与边界**：为什么 `CE2` 要给外部事务多插 4 行 `ce_weight`？因为 InnoDB 选择死锁牺牲者时通常优先回滚 undo 权重较小的事务；给外部事务增加修改行数，才能稳定让 `append()` 成为被回滚的一方，从而确定性验证我们的死锁重试代码路径。

## 4　现场手写或画图

### 题 1（任务卡必考 / SQL 竞态推演与 5 步事务）：画出先 `SELECT` 再 `INSERT` 的竞态、全局 `mid` 跳读时序，并写出 M05 的 5 步事务 SQL

- **题目与前提**：两个事务甲、乙同时以相同的 `(sender_id=1, cid=K)` 向 `uid=2` 发送私聊；要求说明 ① 为什么应用层先查后写失败；② 为什么不能直接用 `mid` 当拉取游标；③ 写出同一租约内的完整 5 步事务 SQL 及每步后置断言。
- **失败判据**：漏掉 `FOR UPDATE`、把 `LAST_INSERT_ID()` 放在跨租约或两步间插入其他自增表、漏写步骤影响行数/溢出校验、误将 `inbox` 主键冲突当成发送键重复。

**参考解答**（对照真实源码，作答前请先遮住）：

1. **先 `SELECT` 再 `INSERT` 竞态**：`READ COMMITTED` 下甲、乙同时 `SELECT` 均得 0 行 → 均进入 `INSERT` → 只有靠 `UNIQUE KEY uq_messages_sender_cid` 令胜者提交、败者收 `1062` 回滚后重查主库。
2. **`mid` 跳读时序**：甲获 `mid=41`（未提交）→ 乙获 `mid=42` 并先提交 → 客户端读到 `42` 推进游标到 `42` → 甲提交 `41` → 客户端下次 `WHERE mid > 42` 漏读 `41`。
3. **5 步事务 SQL**（对应 [mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L60-L81)）：
   ```sql
   -- 显式 READ COMMITTED + START TRANSACTION
   SELECT uid FROM users WHERE uid = ?;                                    -- 断言 1 行，否则回滚->复查->not_found
   INSERT INTO messages(sender_id,cid,kind,target_id,body,created_at)
       VALUES (?, UUID_TO_BIN(?), 'dm', ?, ?, UTC_TIMESTAMP(6));           -- 断言 1 行且 mid in [1, INT64_MAX]；1062 回滚->复查
   SELECT last_seq FROM inbox_head WHERE uid = ? FOR UPDATE;               -- 断言 1 行且 seq in [0, INT64_MAX-1]
   UPDATE inbox_head SET last_seq = last_seq + 1 WHERE uid = ?;            -- 断言 1 行
   INSERT INTO inbox(uid, seq, mid)
       SELECT uid, last_seq, LAST_INSERT_ID() FROM inbox_head WHERE uid = ?; -- 断言 1 行；失败整笔回滚->temporary
   -- COMMIT AND NO CHAIN NO RELEASE（失败报 UNKNOWN）
   ```

**本人作答区（待填写，建议另存 `docs/learning/M05-personal.md`）**：`[待本人独立作答]`

### 题 2（C++ 异步状态机手写）：写出 `SendMessage::Request` 的核心异步编排逻辑

- **题目与前提**：给定异步接口 `MessageStore::{lookup, append}`（回调函数可能内联调用），要求用 C++17 编写 `Request::lookup(Status if_absent)` 与 `Request::append()`，满足对象保活、历史键优先于自发判断、回滚后复查与最多 2 次锁重试。
- **失败判据**：捕获裸 `this` 导致析构悬空；先判 `sender == to` 再查历史键；`lock_retry` 无上限；`duplicate` 回查仍缺行时返回成功。

**参考解答**（对应 [send_message.cpp](../../src/message/send_message.cpp#L8-L42)）：

```cpp
class Request : public std::enable_shared_from_this<Request> {
public:
    Request(MessageStore& store, Intent intent, MessageStore::Done done)
        : store_(store), intent_(std::move(intent)), done_(std::move(done)) {}

    void lookup(Status if_absent = Status::absent) {
        store_.lookup(intent_, [self = shared_from_this(), if_absent] (Result result) {
            if (result.status != Status::absent) return self->done_(result);
            if (if_absent != Status::absent) return self->done_({if_absent});
            if (self->intent_.sender == self->intent_.to) return self->done_({Status::forbidden});
            self->append();
        });
    }
private:
    void append() {
        store_.append(intent_, [self = shared_from_this()] (Result result) {
            if (result.status == Status::duplicate) return self->lookup(Status::temporary);
            if (result.status == Status::not_found) return self->lookup(Status::not_found);
            if (result.status == Status::lock_retry) {
                if (++self->retries_ <= 2) return self->lookup();
                return self->done_({Status::temporary});
            }
            self->done_(result);
        });
    }
    MessageStore& store_;
    const Intent intent_;
    MessageStore::Done done_;
    unsigned retries_ = 0;
};
```

**本人作答区（待填写，建议另存 `docs/learning/M05-personal.md`）**：`[待本人独立作答]`

## 5　复习安排

- **第 1 天**：亲手跑完 [M05 手册](../testing/M05.md#m05-b-本人操作) 的 `M05-B`，用自己的话口述 90 秒版本并记录到 `docs/learning/M05-personal.md`。
- **第 3 天**：遮住答案在白纸上重画 `SEND_DM` 状态机与 5 步原子事务 SQL，独立标出 `COMMIT` 报错与 `step 1` / `step 4` 重复键的不同出口。
- **第 7 天**：按 Q1→Q7 一次一题追问，重点检查能否说清 `CE1`（TLS 断包 `UNKNOWN` 恢复）与 `CE2`（真实死锁重试）的触发条件与观察结果。简历表述须待本人完成复测与确认后整理。
