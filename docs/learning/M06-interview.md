# M06 面试复习资料（审核后）

- **模块**：M06（增量同步与断线恢复）
- **最终 PASS 候选完整哈希**：`925b5470123e7442b1df474b9db1e06198c31b6c`（分支 `feat/m06-sync-recovery`，基线 `3b95bc4affd66a2a2b85d4e1cc2093171ebdf6ec`）
- **审核报告**：[M06-r1.md](../review/M06-r1.md)（裁决：`PASS`，0 项确认缺陷）
- **实测范围与限制**：覆盖 MySQL `8.4.13`（`relayim_m06`，`127.0.0.1:33336`）下按收件人连续 `seq` 增量分页、反向提交不漏读、`limit+1` 与精确 `65536` 字节预算、本机 `CHANGED` 提交后锁外提示、慢连接两级预算保护、CLI SQLite `BEGIN IMMEDIATE` 同事务落地/半页崩溃恢复、独立反例 `CE1`–`CE4` 及四套预设回归。**不包含** Redis 跨节点通知（M07）、好友（M08）、群聊（M09）、磁盘介质损坏恢复与高负载尾延迟基准（M11）。以下讲述稿为**参考材料**，个人实际经历与简历表述须本人复测确认后使用。

## 1　一页速记

- **解决的问题**：让离线重连的用户按收件人连续 `seq` 完整补齐所有已提交消息（即使小 `mid` 后提交也不漏读），在转义膨胀下绝不超出 `65536` 字节帧上限，并让本地收件箱与进度同事务原子落地、可抗半页崩溃与重复拉取。
- **真实设计**：
  1. **严格按 `(uid, seq)` 游标增量查询**：绑定 `(uid, after, limit+1)`，`after` 支持 `"0"` 至 `INT64_MAX`（直接在 SQL 比较避免 C++ 溢出）；`limit` 为整数 `1..50`。
  2. **精确 JSON 字节预算截断**：先序列化空 `PAGE` 信封计费，逐项累加对象与逗号长度，扣减 `more:true` 比 `more:false` 少的 1 字节，确保不超 `65536` 且不返回空页 `more=true`。
  3. **无载荷提示 + 推拉结合**：主库确认 `STORED` 后才在 `SessionDirectory` 锁外发 `{"v":1,"type":"CHANGED"}`（无 `rid`、无身份、无正文、无高水位）；CLI 在 `select` 和 `read_reply()` 中吸收交错提示置 `dirty=True`、丢弃过期 `rid` 的 `PAGE`，空闲 `5..6s` 周期补拉，失败退避防死循环。
  4. **本地 SQLite 原子落地**：`BEGIN IMMEDIATE` 内重读进度、验证 `seq` 连续与载荷一致性、`PRIMARY KEY(account,seq)` + `UNIQUE(account,mid)` 双约束防重复与映射冲突、整页成功后才推进 `progress.last_seq`。
  5. **弱引用与 `post` 前两级字节预算**：`Session::sync()` 回调在 `post` 回到 `strand_` 前预留会话 `256 KiB` + 节点 `64 MiB` 预算，失败即关闭慢连接；析构自动归还。
- **关键 API**：`CommandParser::parse`、`SyncInbox::start`、`page()`、`Session::{sync, direct_message, reserve}`、`SessionDirectory::snapshot`、`inbox.apply`、`Inbox::{notice, read_reply, pull, wait}`。
- **常见坑**：把通知里带的最大 `seq`/`mid` 直接记作已读；用 `mid > ?` 当拉取游标；用 `OFFSET` 翻页；忘记 JSON 控制字符 6 倍转义膨胀或 `true`/`false` 1 字节差值；先推进本地进度再插消息；在锁内调用跨会话 `send()` 或在 `post` 后才检查内存预算。
- **证据边界**：独立目录 `debug`（`3/3`, `34/34`, 重复 `9/9`）、`release`（`3/3`, `33/33`）、`asan`（`3/3`, `34/34`）、进程级 `setarch -R` `tsan`（`3/3`, `34/34`）全部退出 `0`；默认 ASLR 下 TSan 受内核映射限制（`2/3`, 退出 `8`, 0 data race）；`CE1`–`CE4` 全部通过。

### 30 秒项目讲述（参考稿，个人经历待确认）

> RelayIM 的 M06 实现了增量同步与断线恢复。服务端按收件人连续 `seq` 执行 `WHERE uid=? AND seq>? ORDER BY seq LIMIT limit+1` 查询，并逐项做精确 `65536` 字节 JSON 预算截断（含转义膨胀和 `more:true/false` 1 字节差异）；主库确认提交后才向本机在线会话发送无载荷 `CHANGED` 提示，慢连接在 `post` 前预留两级预算并受保护关闭。客户端通过 `BEGIN IMMEDIATE` 在同一 SQLite 事务内校验连续性、幂等比对并更新进度，半页崩溃、重复页、提示丢失和反向提交均能无损恢复。

### 90 秒项目讲述（参考稿，个人经历待确认）

> M06 围绕“不漏读、不超帧、原子恢复”构建了完整的读路径和推拉结合机制。第一是**游标与可见性**：我们拒绝用全局自增 `mid` 或通知高水位作游标，而是复用 M05 行锁分配的收件人连续 `seq`，通过 `reverse.py` 控制“小 `mid` 先分配后提交”的真实 MySQL 8.4 时序，验证按 `seq` 拉取零漏读。第二是**精确帧预算**：由于 JSON 会把控制字符转义膨胀 6 倍，我们在 `SyncInbox::page()` 里以空信封序列化长度起步，用 `json::string_view` 零拷贝逐项计费，并精确扣减 `more:true` 比 `false` 少的 1 字节；我们用独立反例在 `seq 9->10` 进位和混合 UTF-8/`\x00`/引号下卡死 `65536`（返回 3 条）和 `65537`（截断为 2 条且 `more=true`）。第三是**推拉结合与交错吸收**：只有主库 `STORED` 才在 `SessionDirectory` 锁外发送无载荷 `CHANGED`，客户端在 `PING`/`SEND_DM`/`LOGIN` 等待应答时也通过 `read_reply()` 吸收提示置 `dirty`、丢弃过期 `rid` 的 `PAGE`，失败时保持 5–6 秒退避不被提示风暴打成死循环，提示全丢也能靠周期补拉恢复。第四是**本地原子性与服务端背压**：SQLite 用 `BEGIN IMMEDIATE` 将校验、插行和更新 `progress` 绑定为同一事务（半页 `os._exit(42)` 后重启仍为旧游标），服务端在 `asio::post` 前完成两级 `ByteBudget` 预留，避免慢客户端堆积大 `PAGE` 拖垮节点。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|游标分页 `after` vs `OFFSET` 深度分页|范围索引直接定位 `seq > after` 取 `limit+1`，时间与位置无关；`OFFSET` 必须扫描并丢弃前面所有行|[sync_inbox.cpp](../../src/message/sync_inbox.cpp#L53-L56)；[004_inbox.sql](../../db/migrations/004_inbox.sql)|用 `OFFSET page*size` 在并发写入时重复或漏行，深翻页随历史增长线性变慢|
|提交可见性与 `READ COMMITTED`|`AUTO_INCREMENT` 不按提交顺序可见；行锁串行化收件人 `seq` 才使游标单调无缺口|[reverse.py](../../tests/sync/reverse.py)；[early_mid.cpp](../../tests/sync/early_mid.cpp)|直接 `WHERE mid > last_mid`，慢事务提交的旧 `mid` 被永久跳过|
|JSON 转义膨胀与帧字节预算|控制字符 `\x00..\x1f` 会序列化为 6 字节 `\u00XX`，`"` 与 `\` 各翻倍；信封元数据与布尔值长度也会变化|[sync_inbox.cpp](../../src/message/sync_inbox.cpp#L20-L48)；`CE1`|只按 UTF-8 原文长度 `4096` 估算或漏扣 `true`/`false` 差值，导致单帧超 `65536` 断开连接|
|SQLite `BEGIN IMMEDIATE` 与原子恢复|延迟事务升级写锁易报 `SQLITE_BUSY`；`BEGIN IMMEDIATE` 立即获取写锁，整页写与进度更新同事务提交|[inbox.py](../../clients/cli/inbox.py#L35-L62)；[local_test.py](../../tests/sync/local_test.py)|先更新进度再写消息（崩溃丢消息），或只靠客户端内存判重不加唯一约束|
|推拉结合与 `dirty` 合并|提示只负责低延迟唤醒，可重复/丢失/乱序；在途请求期间新提示只置 `dirty` 布尔，结束后再续拉，避免丢失唤醒|[inbox.py](../../clients/cli/inbox.py#L72-L119)；[triggers.py](../../tests/sync/triggers.py)|并发发起多个 `SYNC` 造成乱序回包；或在 `pull` 结束时无条件清空 `dirty` 漏掉在途新提示|
|Asio 弱引用、`post` 前预算与锁外通知|异步 DB 回调不能持有 `Session` 强引用；跨线程投递前必须先预留有界内存，且避免持目录锁调 `send()`|[session.cpp](../../src/net/session.cpp#L134-L180)；[session_directory.cpp](../../src/net/session_directory.cpp)|在 `post` 后检查队列上限导致内存失控；持 `SessionDirectory::mutex_` 调用下游方法引发死锁或放大锁粒度|

## 3　面试官常见提问及追问

### Q1（任务卡首问）：为什么不能把通知里的最大值记作已读？

- **30 秒参考回答**：因为**通知里的高水位不证明中间消息已经提交对端可见，更不证明已经持久化到本机本地库**。如果通知携带 `max_seq=10` 而客户端本地还在 `seq=5`，一旦直接把游标改到 `10`：要么中间 `6..9` 还没提交或网络丢失就被永久跳过；要么客户端随后在写盘前崩溃，重连后就彻底丢掉了 `6..10`。在本项目中，`CHANGED` 连高水位都不带（固定 `{"v":1,"type":"CHANGED"}`），只用来置 `dirty=True` 触发按本地已提交 `after` 游标的 `SYNC` 拉取。
- **深入解释**：即使通知来自刚提交的某条事务，在多发送者并发或跨节点（M07）环境下，通知到达顺序与消息提交/可见顺序完全没有偏序保证；同时本地 UI 和进度必须以 SQLite 同一事务提交成功的 `received` + `progress` 为唯一事实源。
- **源码/测试证据**：[contracts/protocol.md](../../contracts/protocol.md#L73-L75)、[session.cpp](../../src/net/session.cpp#L166-L171)、[inbox.py](../../clients/cli/inbox.py#L72-L77)；`CE2b2` 实证 `CHANGED` 全丢时 `SYNC` 依然恢复，`triggers.py` 实证乱序/伪造 `PAGE(seq=8)` 被丢弃。
- **下一层追问与边界**：如果有人坚持“为了省一次 RTT，通知里就带消息正文顺便写本地行不行？”不行——除非同时解决乱序空洞（收到 `seq=10` 但 `seq=9` 还没到时绝不能推进游标，必须引入本地缓存与补洞状态机）以及多端脱敏/权限校验，复杂度急剧上升而可靠收益极低。

### Q2（并发可见性）：两个发送者反向提交时，为什么按 `seq` 分页不会漏消息？

- **30 秒参考回答**：写入端在同一个事务内对收件人的 `inbox_head` 行执行 `SELECT last_seq ... FOR UPDATE` 加排他锁，然后再递增 `last_seq` 并插入 `inbox`。如果事务甲先拿到较小 `mid` 但卡住未提交，后来的事务乙若先抢到 `inbox_head` 行锁就会先拿到 `seq=1` 并提交，乙释放锁后甲才能拿到 `seq=2` 提交。因此客户端第一次 `SYNC(after=0)` 读到乙（`seq=1`），下次 `SYNC(after=1)` 必然能读到甲（`seq=2`），绝不会漏读。
- **深入解释**：全局 `AUTO_INCREMENT` 主键 `mid` 只在语句分配时递增、不在提交时串行；而 `seq` 由收件人粒度的悲观行锁保证**提交顺序与序号顺序严格一致**。代价是单个热点收件人的写事务会串行排队。
- **源码/测试证据**：[early_mid.cpp](../../tests/sync/early_mid.cpp)、[reverse.py](../../tests/sync/reverse.py)（实测 `target=207 seq_order=1404,1403 mid_filter=0 seq_filter=1`）。
- **下一层追问与边界**：为什么 `SyncInbox::start()` 要用 `LIMIT limit+1` 而不是先 `COUNT(*)` 再 `LIMIT limit`？因为多读 1 行既能无额外查询往返地精确判断 `more`，又能保证在单一查询快照内保持结果一致（避免两次查询之间新写入造成 `more` 抖动）。

### Q3（字节预算与边界）：为什么 `SyncInbox::page()` 里要减去 `(more ? 1 : 0)`？单条消息全转义会不会撑爆 `65536` 帧？

- **30 秒参考回答**：因为初始化信封时用了 `"more":false`（5 字节）；如果当前项放进去后 `rows` 里还有剩余行（即 `more=true`），最终 JSON 会把 `false` 换成 `true`（4 字节），刚好少 1 字节。如果漏减这 1 字节，在总长恰好 `65536` 时会误算成 `65537` 而多截断一条。单条消息正文上限 `4096` UTF-8 字节，最坏每个字节都转义为 6 字节 `\u00XX` 也只有 `24576` 字节，加上字段名和信封远小于 `65536`，所以永远放得下，代码还有 `if (items.empty() && !rows.empty())` 兜底禁止返回空页 `more=true`。
- **深入解释**：计算顺序必须包含：空数组信封 + 每条对象实际序列化长度 + 元素间逗号（首项除外）+ `next` 字符串从空串补齐为当前 `seq` 的十进制位数 - `(more ? 1 : 0)`。
- **源码/测试证据**：[sync_inbox.cpp](../../src/message/sync_inbox.cpp#L20-L48)；`CE1`（`exact_body=65536 rows=3 next=10 more=True`、`+1B_trunc_body=49322 rows=2 next=9 more=True`、`resume=10,11`）。
- **下一层追问与边界**：`SyncInbox::start()` 中为什么 `after = INT64_MAX` 不会触发 C++ 有符号溢出？因为服务端直接把 `request.after` 绑定到 SQL `WHERE i.seq > {}`，未在 C++ 里执行 `after + 1`。

### Q4（客户端事务恢复）：如果客户端写到一页的一半就崩溃了，重启后怎么恢复？如果服务端发来一个“前半重叠一致、后半 `mid` 冲突”的脏页呢？

- **30 秒参考回答**：`inbox.apply()` 使用 `BEGIN IMMEDIATE` 将整页验证、旧范围逐列比对、新行插入和 `progress.last_seq` 更新包在同一个 SQLite 事务里。半页崩溃时 SQLite 自动回滚未提交事务，重启后游标停在旧位置，重新 `SYNC` 就能完整补齐；如果页内前半一致而最后一条撞了 `UNIQUE(account, mid)` 或载荷不符，`IntegrityError`/`InvalidPage` 会让**整页回滚**，连同页内前面已经插入的新行一起撤销，游标绝不前进。
- **深入解释**：本地表 `received` 同时建立了 `PRIMARY KEY(account, seq)` 与 `UNIQUE(account, mid)`。空页或完全重复的老页（`end <= saved`）在逐字段核对通过后不会回退 `progress.last_seq`。
- **源码/测试证据**：[inbox.py](../../clients/cli/inbox.py#L29-L62)；`local_test.py`（半页 `os._exit(42)` 重启游标仍为 `1`）与 `CE4c`（重叠页 `[4,5,6(新),7(冲突/错目标)]` 回滚后 `seq=6` 零残留）。
- **下一层追问与边界**：在 M06 手测里为什么要求不同设备或清空重装后用不同的 `--profile`？因为 `progress` 和 `received` 存储在设备本地 `build/cli/<profile>.sqlite3` 中，服务端不记录设备游标；若服务端清库重来而客户端沿用旧 `profile`，本地会拒绝旧范围载荷冲突并卡住。

### Q5（协议交错）：当客户端正在等 `PING`、`LOGIN` 或 `SEND_DM` 的应答时，服务端刚好推来一条 `CHANGED` 怎么办？

- **30 秒参考回答**：登录后客户端所有同步请求（`PING`、`SEND_DM`、`LOGIN`/`REGISTER`、`SYNC`）都统一走 `Inbox.read_reply(sock, rid)` 读取 循环：遇到匹配当前 `rid` 且 `type(v) is int and v == 1` 的帧才返回给调用方；遇到 `{"v":1,"type":"CHANGED"}` 就置 `self.dirty = True` 继续读下一帧；遇到 `rid` 不匹配的 `PAGE` 直接忽略；遇到其他未知帧则抛 `ValueError`。命令结束后回到主循环，`wait()` 看到 `dirty=True` 且无失败退避就会立即发起 `SYNC`。
- **深入解释**：另外，为什么不会出现刚发送 `LOGIN` 时 `CHANGED` 就早于 `LOGGED_IN` 到达？因为服务端 `Session::auth_result()` 在同一 `strand_` 里先调 `directory_->bind_user(id_, uid)`，紧接着同步调用 `reply_body(LOGGED_IN)` 直接 `enqueue()`；而跨会话发 `CHANGED` 必须经 `asio::post(strand_, ...)` 排队，顺序必然晚于 `LOGGED_IN`。
- **源码/测试证据**：[inbox.py](../../clients/cli/inbox.py#L72-L87)、[main.py](../../clients/cli/main.py#L35-L36)、[outbox.py](../../clients/cli/outbox.py#L54)；`triggers.py`（`PONG` 前插入 `CHANGED`）与 `CE4a`（`dm` 重试和二次 `login` 前注入 `CHANGED` + 旧 `PAGE`）。
- **下一层追问与边界**：为什么 `SYNC` 报错后收到连发 5 次 `CHANGED` 不会打成死循环重拉？因为 `Inbox.wait()` 写了 `if self.dirty and not self.failures: return 0`，失败期间强制走 `5..6s` 退避定时器。

### Q6（服务端并发与背压）：如果一个在线接收端故意不读 socket，同时发送端不断发消息且慢端发大页 `SYNC`，服务端会内存暴涨吗？

- **30 秒参考回答**：不会。服务端实现了会话级（默认 `256 KiB`）和节点级（默认 `64 MiB`）两级原子 `ByteBudget`。无论是跨会话 `Session::send(hint)` 还是 `Session::sync()` 的 DB 回调，都必须在 `asio::post(strand_, ...)` **之前**调用 `reserve()` 预留整帧长度；一旦超限就立即调用 `session->stop()` 断开慢连接并递增 `overloads`，同时 `Frame` RAII 析构保证哪怕是“会话预算够、节点预算不够”的部分预留或关闭竞争都会精准归还字节。
- **深入解释**：`Session::direct_message()` 仅在 `result.status == message::Status::stored` 时于 `SessionDirectory::snapshot(to)` 锁外遍历 `weak_ptr` 快照调用 `send()`，因此某个慢收件人关闭或过载完全不影响发送端回包，也不影响同一账号的其他健康连接。
- **源码/测试证据**：[session.cpp](../../src/net/session.cpp#L140-L156)、[session.cpp](../../src/net/session.cpp#L283-L308)；`CE2c`（`--session-bytes 2048`，慢连接被关、`overloads=1`、健康连接 `limit=1` 无损拉满 40 条、退出 `active=0 bytes=0`）。
- **下一层追问与边界**：注意 `CE3` 中同时发起 11 个登录时会有 3 个被拒，原因是什么？那是 `src/app/main.cpp` 中 M04 的 `CpuPool{2, 8}` 有界密码哈希队列保护（容量 8），避免高并发登录耗尽 CPU 和内存。

### Q7（优化器与退化权衡）：如果所有通知都丢失了，系统多久能恢复？空轮询成本怎么算？`EXPLAIN` 有什么实测发现？

- **30 秒参考回答**：即使通知 100% 丢失，客户端也会在 `5..6s`（平均 `5.5s`）软周期到期后主动补拉；按估算，1000 台在线设备平均每秒空查询约 `1000 / 5.5 ≈ 182` 次（属于估算，非本机压测数据）。在 `CE3` 对 64 行收件箱的真实 MySQL `8.4.13` `EXPLAIN` 中，`messages` 精准命中 `eq_ref PRIMARY`，而 `inbox` 因数据量小被优化器选为覆盖二级索引 `uq_inbox_uid_mid` 并附带 `Using where; Using index; Using filesort`。
- **深入解释**：M06 复用 `async_transaction()` 做只读分页查询会多出设置隔离级别、`START TRANSACTION`、`COMMIT` 三次往返；进入 M11 大数据量基准时需重点复查大收件箱是否切回 `PRIMARY (uid, seq)` range 扫描以及评估只读 autocommit 查询辅助（审核报告 `R2`、`O1`）。
- **源码/测试证据**：[docs/03-delivery.md](../03-delivery.md)、[sync_inbox.cpp](../../src/message/sync_inbox.cpp#L51-L63)；`CE2b2`（无提示主动 `SYNC` 恢复）与 `CE3` `EXPLAIN` 实测。
- **下一层追问与边界**：如果产品要求亚秒级通知恢复且不能承受高频空轮询，应该怎么演进？先测长轮询或增量批查，再考虑同事务写 `outbox` 表由后台工作者重试发布提示，但仍然**不能**删掉持久化收件箱。

## 4　现场手写或画图

### 题 1（任务卡必考 / 分页 SQL 与游标对比）：手写 M06 分页 SQL，并解释 `after` 游标与 `OFFSET` 的差别

- **题目与前提**：已知表 `inbox(uid, seq, mid)`（主键 `(uid, seq)`）与 `messages(mid, sender_id, kind, target_id, body)`（主键 `mid`）；要求写出按收件人增量拉取一页并判断是否还有更多行的 SQL，并对比 `after` 与 `OFFSET` 在性能、一致性与跳转能力上的差别。
- **失败判据**：用 `mid > ?` 代替 `seq > ?`；漏写 `ORDER BY i.seq`；未用 `limit + 1` 或等价方式判断 `more`；漏写 `i.uid = ?` 导致越权读取。

**参考解答**（对照 [sync_inbox.cpp](../../src/message/sync_inbox.cpp#L53-L56)，作答前请先遮住）：

```sql
SELECT i.seq, m.mid, m.sender_id, m.kind, m.target_id, m.body
FROM inbox AS i
JOIN messages AS m ON m.mid = i.mid
WHERE i.uid = ? AND i.seq > ?
ORDER BY i.seq
LIMIT ?;  -- 绑定 (uid, after, limit + 1)
```

- **`after` vs `OFFSET`**：
  - 性能：`after` 走范围定位 `i.seq > ?`（无需扫描历史页），`OFFSET 10000` 需扫描并丢弃前 10000 行。
  - 一致性：`after` 锚定具体业务进度，并发写入新消息不会导致重复/漏读；`OFFSET` 在列表头部插入/删除时会漂移。
  - 局限：`after` 只能顺序向后翻页，不能直接跳到任意“第 K 页”。

**本人作答区（待填写，建议另存 `docs/learning/M06-personal.md`）**：`[待本人独立作答]`

### 题 2（本地事务与推拉状态机）：手写 `inbox.apply` 核心校验逻辑并画出 `dirty` 合并状态机

- **题目与前提**：给定 `db`、`account`、`after`、`limit`、`page`，要求写出确保“半页崩溃不丢、重复页幂等、映射冲突整页回滚、空页不回退游标”的核心事务代码，并画出包含 `Idle`、`Pulling`、`Dirty`、`Backoff` 的状态流转图。
- **失败判据**：不在同一事务内更新 `received` 与 `progress`；忘记在事务内重读 `saved`；未对 `seq <= saved` 做全字段载荷比对；失败时收到 `CHANGED` 立即 0ms 重试。

**参考解答**：对照 [inbox.py](../../clients/cli/inbox.py#L29-L62) 与 [M06 技术文档第 3.3 节](M06.md#33-客户端-inbox-触发合并与退避状态机)。

**本人作答区（待填写，建议另存 `docs/learning/M06-personal.md`）**：`[待本人独立作答]`

## 5　复习安排

- **当天**：结合 [M06 手册](../testing/M06.md) 完成 M06-B 亲测后，脱稿口述 90 秒总结，并回答第 4 节两题。
- **第 3 天**：遮住答案重画 `SYNC -> SyncInbox -> PAGE`（标注 `post` 前预算与 `more:true/false` 1 字节差）和 CLI `Inbox` 状态机。
- **第 7 天**：按“问题—约束—方案—证据—限制”逐一抽答第 3 节 Q1–Q7；本人原答、疑问与纠错另存 `docs/learning/M06-personal.md`。简历表述仅在本人实际复测与确认贡献后撰写。
