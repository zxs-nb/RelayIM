# M07 面试复习资料（审核后）

- **模块**：M07（双节点与 Redis 通知）
- **最终 PASS 候选完整哈希**：`cc5c123aa960a4fbf6c768bcc44ac225122b255e`（分支 `feat/m07-cluster`，基线 `97073ef688bd929f11e1029fed68ce4feb50fb16`，r1 `3026e18ece734c3dad23e9289498204b109ee33f`）
- **审核报告**：[M07-r2.md](../review/M07-r2.md)（裁决：`PASS`，0 项确认缺陷） · [M07-r1.md](../review/M07-r1.md)（`CHANGES`，`D1` 已在 r2 修复）
- **实测范围与限制**：覆盖同机回环双节点 A/B 共用 MySQL `8.4.13`（`relayim_m07`，`127.0.0.1:33337`）与私有 UDS Redis `7.0.15`（频道 `relay.v1.changed`）、发布/订阅双独立连接与独立 strand、`HintQueue` 合并限流、`PushBuffer` 分片安全接收、30 秒断服降级与恢复、1,000 条突发与 150,000 条慢连接隔离、四套预设与并发压测。**不包含**跨主机 Redis/TLS/ACL、Nginx stream、M10 联合故障与 M11 长时尾延迟基准。以下讲述稿为**参考材料**，个人经历与简历表述须本人复测确认后使用。

## 1　一页速记

- **解决的问题**：让甲连节点 A、乙连节点 B 时跨节点消息能毫秒级触发同步；Redis 故障、阻塞或晚启动只退化时延（靠周期 `timer` 补拉），绝不影响 MySQL 提交可靠性。
- **五项核心设计**：
  1. **发布/订阅双连接双 strand**：`publisher` 与 `subscriber` 各自独占 `boost::redis::connection` 与 `strand`，避免 `async_receive2` 阻塞 `async_exec`（官方文档警示同连接耦合易死锁）。
  2. **仅发布 `uid` + 本机 `SessionDirectory`**：频道 `relay.v1.changed` 只传规范正十进制 `uid`，无正文、无 `mid`；订阅回调只调 `notify_local(uid)`，不再次发布，防止循环风暴。
  3. **`HintQueue` `post` 前 256-uid 有界合并**：入队前加锁查重、判上限、`wake` 单消费者唤醒；`pop()` 在 `PUBLISH` **发起前**摘除 `uid`，允许在途期间新提交重新排队。
  4. **`PushBuffer` 完整响应边界暂存（r2 修复 `D1`）**：ADL `boost_redis_adapt` 在 `current` 暂存在途节点、仅 `on_done()` 移入 `ready`，`receive()` 只清空 `ready`，避免跨读块分片丢帧及单条 `-ERR` 连坐，也避开 Boost `1.92.0` `flat_tree::clear()` 缺陷。
  5. **自动重订阅 + 独立超时 + CLI 保活**：`setup.setup.subscribe({channel})` 每次建连自动重订阅；`PUBLISH` 加 `cancel_after(500ms)`；CLI 在 `--sync-seconds 60` 下每 ≤20 s 发 `PING` 保活并标注 `source=hint/timer/login/manual/more`。
- **关键 API**：`SessionDirectory::{committed, notify_local}`、`HintQueue::{push, pop, stop}`、`PushAdapter::{on_init, on_node, on_done}`、`RedisNotifier::{start, publish, stop, report}`、`std::from_chars`、`asio::cancel_after`。
- **常见坑**：用在线状态决定是否写库；在 `PUBLISH` 回调里才摘除 `uid`（吞掉在途新提交）；用 `generic_response` + `clear()` 接 `async_receive2`（分片丢帧）；误用 Boost `1.92.0` `generic_flat_response`（`erase_first` 未减 `buff.size`）；订阅回调里调用 `async_exec` 或把提示再发回 Redis；忘记 `notify_local(0)` 会触发 `snapshot(0)` 全量广播。
- **证据边界**：独立目录 `debug`（`6/6`, `40/40`）、`release`（`6/6`, `39/39`）、`asan`（`6/6`, `40/40`）、进程级 `setarch -R` `tsan`（`6/6`, `40/40`）全部退出 `0`；默认 ASLR 下 TSan 受内核映射限制（`0/6`, 退出 `8`, 0 data race）；`CE-R2a`、`CE-R2b`、`ce_r2_asan`/`ce_r2_tsan` 全部通过。

### 30 秒项目讲述（参考稿，个人经历待确认）

> RelayIM 的 M07 用 Boost.Redis 实现了双节点跨节点提示与 Redis 降级恢复。提交 MySQL 成功后，节点向公共频道 `relay.v1.changed` 只发布目标 `uid`（无正文），发布与订阅使用独立连接和 `strand`，发布侧通过有界 `HintQueue`（256 个不同 `uid`）在 `post` 前合并重复提示并加 `500 ms` 超时，订阅侧自动重订阅并只投递本机连接目录。Redis 掉线 30 秒期间发送端仍正常返回 `STORED`，接收端依靠周期同步补齐，恢复后自动回到 `source=hint` 快速路径。

### 90 秒项目讲述（参考稿，个人经历待确认）

> M07 的核心原则是“**MySQL 唯一事实源，Redis 只做可丢弃的加速提示**”。架构上每个节点维护两条独立的 `boost::redis::connection` 和各自 `strand`：发布侧在 `SessionDirectory::committed()` 中先走本机通知，再进入 `HintQueue` 在 `asio::post` 前完成去重、合并和 256-uid 上限保护，而且 `pop()` 在发起 `PUBLISH` 前摘除 `uid`，避免在途期间新提交被旧请求吞掉；每次 `PUBLISH` 绑定 `cancel_after(500ms)`，挂起或报错只计入 `publish_failures`，绝不阻塞 `STORED` 或拖慢 `SIGTERM`。订阅侧把 `subscribe` 放进 `config.setup`，让节点先启动或断线重连后都能自动 `HELLO 3 + SUBSCRIBE`，回调只调 `notify_local` 防止回流循环，并用 `std::from_chars` 严格校验正 `int64_t`。在 r1 审核中我们独立发现并复现了一个真实边界缺陷：使用 `generic_response` + `batch.clear()` 在真实 Redis 突发 100 条（>4096 B 读块）时会把跨块分片的合法推送切成两次 `invalid` 并丢帧（`99/100`）；同时发现 Boost `1.92.0` 的 `generic_flat_response::erase_first` 未扣减 `buff.size`。r2 通过自定义 `PushBuffer`/`PushAdapter` 仅在 `on_done()` 提交完整响应、限定 4 节点 × 19 字节并隔离单条 `-ERR`，在 1,000 条突发、逐字节滴灌、50 KiB 恶意载荷与 150,000 条慢连接隔离下均实现零丢帧、零误报。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|Redis Pub/Sub 语义|Fire-and-forget，不持久化、无 ACK、不保留离线消息；订阅者断线期间发布的消息永久丢失|[docs/testing/M07.md](../testing/M07.md#两终端最小实验)；[M07-B 降级](../testing/M07.md)|拿 Pub/Sub 当消息队列或省掉 DB 收件箱，断线或重订阅窗口直接丢消息|
|Boost.Redis 双连接与自动重订阅|`async_receive2` 累积 256 推送会暂停读套接字，与同连接 `async_exec` 互等易死锁；`request::subscribe` 由 `subscription_tracker` / `setup` 在重连时重放|[redis_notifier.cpp](../../src/notify/redis_notifier.cpp#L69-L101)；[redis_notifier.cpp](../../src/notify/redis_notifier.cpp#L133-L145)|发布订阅共用一条连接导致死锁；只在建连成功后手工 `async_exec SUBSCRIBE` 导致重连丢订阅|
|RESP3 流式解析与分片缓冲|解析器可在 `needs_more` 前通过 `on_node` 提前吐出部分节点；业务回调只能在 `on_done` 后消费完整消息|[redis_notifier.cpp](../../src/notify/redis_notifier.cpp#L27-L59)；[M07-r1.md](../review/M07-r1.md)|直接用 `generic_response` 并在每次唤醒 `clear()`，跨读块分片丢帧且虚增 `invalid`|
|事件合并、限容与单消费者唤醒|在 `post` 前用短锁维护“待办集合 + FIFO + `active_`”状态，保证最多一个在途消费者且不丢唤醒|[hint_queue.hpp](../../src/notify/hint_queue.hpp#L11-L58)；[queue.cpp](../../tests/cluster/queue.cpp)|每条提交无界 `post` 压垮 Redis 与内存；或等 `PUBLISH` 回调完再删集合元素吞掉新提交|
|广播放大 vs 定向路由|单频道扇出到全部 $N$ 个订阅节点，无路由状态；定向频道减少带宽但需维护 `uid -> node` 租约与失效清理|[decisions.md](../adr/decisions.md) D07；[contracts/protocol.md](../../contracts/protocol.md)|低节点规模过早引入分布式路由缓存，徒增陈旧路由与多端一致性故障|
|在线状态与 DB 持久化边界|“查在线”与“写数据库/投递”跨节点、跨网络无法原子绑定，用户随时可能断线或重连到另一节点|[session.cpp](../../src/net/session.cpp#L156-L176)；[M07.md](../modules/M07.md)|先查在线再决定写离线表，并发下线竞态直接导致消息永久丢失|

## 3　面试官常见提问及追问

### Q1（任务卡首问）：为何不把在线状态作为是否写库的依据？

- **30 秒参考回答**：因为**在线状态随时变化，连接状态与数据库提交无法原子绑定**。如果甲发消息时乙刚断开但节点还没检测到（或刚在另一节点重连），按“乙在线就不写库、直接推送”的做法会导致 TCP 写到死连接或半开连接上，而数据库又没落盘，消息就永久丢失了；同时多设备登录时一台在线也不代表另一台收到。本项目无论在线与否一律先原子写入 MySQL 的 `messages` 与 `inbox`，`STORED` 后才发可丢弃的提示。
- **深入解释**：即使使用分布式事务也无法把内核 TCP 缓冲区“对端已收到”和磁盘提交绑定为原子操作。保持 MySQL 为唯一事实来源，就能把“在线感知”降级为纯粹的**延迟优化**。
- **源码/测试证据**：[session.cpp](../../src/net/session.cpp#L168-L175)、[M07.md](../modules/M07.md)；`CE2a` 实证发送端立即断连、以及 `cluster_B` 实证 Redis 离线 30 秒，消息依然完整入库并可恢复。
- **下一层追问与边界**：如果面试官追问“那在线状态还有什么用？”在本项目中只用来维护本机 `SessionDirectory`（决定往哪些活跃 TCP 连接推 `CHANGED`），不参与持久化和已读确认。

### Q2：为什么发布和订阅必须用两条独立 `boost::redis::connection` 和两个独立 `strand`？

- **30 秒参考回答**：两个原因：**防死锁**和**故障/延迟隔离**。Boost.Redis 官方明确规定 `async_receive2` 内部推送缓冲满（256 条）时会暂停 socket 读取，若同一条连接既收推送又发 `async_exec` 且回调互相等待，读写就会死锁；其次，给发布和订阅各配一条 `strand`，让 `request`/`reply` 与 `PushBuffer`/`async_receive2` 各自单线程串行执行，互不争用状态，也无需对连接对象加粗粒度互斥锁。
- **深入解释**：两条连接拥有各自独立的 `async_run` 循环、健康检查（1 秒）与重连计时器（250 ms）。发布端停滞或命令报错（例如 `--rename-command PUBLISH ""`）不会阻断订阅端继续接收。
- **源码/测试证据**：[redis_notifier.cpp](../../src/notify/redis_notifier.cpp#L69-L101)、[M07-handoff.md](../review/M07-handoff.md)；`CE1` 挂起 `PUBLISH` 时订阅端依然正常消费推送并在 `7 ms` 内完成 `SIGTERM` 退出。
- **下一层追问与边界**：`relayim_redis` 为什么单独拆成静态库？因为 Boost.Redis `1.92.0` 使用头文件实现方式 `<boost/redis/src.hpp>`，全链接目标只允许一个翻译单元包含它，拆成 `relayim_redis` 后让 `dependency_probe` 与 `relayim_notify` 共享同一份实现。

### Q3：`HintQueue` 是怎么做到 `post` 前限流合并、且不丢失在途 `uid` 新提交的？

- **30 秒参考回答**：`HintQueue` 内部用一把互斥锁保护 `order_`（FIFO `deque`）、`pending_`（去重 `unordered_set`）、`active_`（是否存在在途消费者）和 `closed_`。`push(uid)` 先查重和容量（256），只有当 `active_` 从 `false` 变为 `true` 时才返回 `wake`，由该调用方执行唯一一次 `asio::post`；消费者 `next()` 调用 `pop()` 时**先在发起 `PUBLISH` 之前**把 `uid` 从 `pending_` 摘掉，所以 `PUBLISH` 飞行期间如果同一个 `uid` 又有新消息提交，它会重新入队并在当前发布完成后再发一次。
- **深入解释**：空队列把 `active_` 置回 `false` 与 `push()` 检查 `active_` 共用同一把锁，彻底消除了“检查空 → 另一线程入队看到 `active_=true` 不唤醒 → 消费者退出”的丢唤醒竞态。
- **源码/测试证据**：[hint_queue.hpp](../../src/notify/hint_queue.hpp#L11-L58)、[queue.cpp](../../tests/cluster/queue.cpp)（10,000 次重复仅 1 次唤醒、第 3 个溢出、在途同键可再排）、`ce_r2_asan`/`ce_r2_tsan`（8 生产者并发压测零 data race）。
- **下一层追问与边界**：队列满 256 个不同 `uid` 时怎么办？直接返回 `full`、`dropped++` 并丢弃提示，绝不阻塞 MySQL 完成回调线程，也绝不无界增长内存；丢掉的提示由客户端周期 `SYNC` 兜底。

### Q4（独立审核反例 `D1`）：为什么 r1 在真实 Redis 突发 100 条时会丢提示并误报 `invalid=2`？为什么没直接换 `generic_flat_response`？

- **30 秒参考回答**：r1 把订阅接收对象设为 `boost::redis::generic_response`，并在 `receive()` 每次唤醒时 `batch.clear()`。Boost.Redis `1.92.0` 的 `general_aggregate<Result>` 在 `on_init()`/`on_done()` 什么都不做，解析器遇到 `4096` B 读块边界时会把未读完消息的前几个节点提前塞进共享向量；`clear()` 会直接销毁前半段，下半段到达后失去根节点，同一条合法推送两次被判非法（`REPRO-1B` 100 条丢成 `99/100`，`invalid=2`）。而 Boost `1.92.0` 的 `generic_flat_response` 在 `flat_tree.ipp` 的 `erase_first()` 里漏写了 `buff.size -= num_bytes`，持续分片流下内部缓冲会只增不减。所以 r2 用约 30 行的自定义 `PushBuffer`/`PushAdapter`，在 `current` 暂存在途节点、仅 `on_done()` 提交到 `ready`，`receive()` 只清空 `ready`，同时限制 4 节点 × 19 字节并按单条隔离 `-ERR`。
- **深入解释**：重连时如果断在前一条半帧中，`multiplexer::reset()` 会重置解析器，下一条响应开头触发 `on_init()` 把旧 `current` 清零，不产生任何虚假 `invalid`（已在 `CE-R2a` 实证）。
- **源码/测试证据**：[redis_notifier.cpp](../../src/notify/redis_notifier.cpp#L27-L59)、[M07-r1.md](../review/M07-r1.md)、[M07-r2.md](../review/M07-r2.md)；`cluster_fragment`（`2/0/0`）、`cluster_mixed`（`2/0/1`）、`cluster_C`（`BURST=128`, `131/4`）、`CE-R2b`（`1,000/1,000` + `150,000/150,000`, `invalid=0`）。
- **下一层追问与边界**：为什么 `on_node` 发现 `size > 4` 或 `value.size() > 19` 不直接返回解析错误中断连接？因为那样一条恶意/异常推送会把整条健康订阅连接踢断；“继续读完到 `on_done` 再由 `consume` 拒绝并计 `invalid++`”能保证协议帧流同步不断裂。

### Q5：为什么只用一个频道 `relay.v1.changed` 并只传 `uid`？广播成本怎么估？会不会循环发布？

- **30 秒参考回答**：只传 `uid` 可避免在 Redis 中暴露消息正文、身份和令牌，同时让每条消息体极短（固定 16 B 频道 + ≤19 B `uid`）。只用公共频道能避免维护容易陈旧的跨节点 `uid -> node` 路由表，代价是 1 次 `PUBLISH` 会被广播到全部 $N$ 个订阅节点（两节点放大 2×）。不会循环发布，因为 `SessionDirectory::committed()` 调 `publish_`，而 Redis 订阅回调只调 `notify_local()`，绝不再次调用 `publish()`。
- **深入解释**：当集群节点数 $N$ 从 2 涨到数十上百时，总订阅下行流量为 $Q_{\text{write}} \times N$，此时就需要评估按节点分片/定向频道（例如 `relay.v1.node.<id>` + 轻量路由表或一致性哈希）。此外还要注意 `notify_local(uid)` 开头校验 `if (uid <= 0) return;`，因为 `SessionDirectory::snapshot(0)` 的约定是返回全量会话（停机专用）。
- **源码/测试证据**：[contracts/protocol.md](../../contracts/protocol.md#L77-L82)、[session_directory.cpp](../../src/net/session_directory.cpp#L6-L20)；`cluster_A` 验证重复发布 3 次仍仅落地 1 条。
- **下一层追问与边界**：发布者自己也订阅了同一频道，所以本机用户可能同时收到本机快速提示和 Redis 回流提示。我们接受这种重复，代价是客户端可能多一次空 `SYNC` 查库，换取发布/订阅逻辑完全对称无特判。

### Q6：Redis 挂掉 30 秒，或者接收了 `PUBLISH` 却卡住不回包，为什么 `SEND_DM` 不卡、停机也不挂死？

- **30 秒参考回答**：因为 `Session::direct_message()` 在 MySQL 确认提交后**独立**返回 `STORED` 和投递 `HintQueue`，完全不等待 Redis 应答。当 Redis 接受了 `PUBLISH` 却挂起不回复时，`cancel_after(500ms)` 会在 500 ms 后触发 Boost.Redis 的 `mark_abandoned()` 放弃等待，晚到的 `:1` 响应被安全忽略；收到 `SIGTERM` 时 `stop()` 先封 `queue`，再向两条 `strand` 投递 `cancel(operation::all)`，立即取消挂起的 `async_receive2`、重连计时器和 `async_exec`。
- **深入解释**：注意在 `cluster_B` 手测与回归中，Redis 离线期间客户端依赖默认 `5..6 s` 周期 `SYNC` 补齐 5 条消息；而在 `--sync-seconds 60` 的 `M07-A` 长周期实验中，CLI 每最多 20 秒发一次 `PING` 防止触发服务端 60 秒空闲超时断连，且 `PING` 不改变 `SYNC` 截止时间也不推进游标。
- **源码/测试证据**：[redis_notifier.cpp](../../src/notify/redis_notifier.cpp#L123-L131)、[redis_notifier.cpp](../../src/notify/redis_notifier.cpp#L169-L180)、[main.py](../../clients/cli/main.py#L75-L84)；`CE1` 挂起 `PUBLISH` 时 `SIGTERM` 退出仅耗时 `0.007 s`、`active=0 bytes=0`。
- **下一层追问与边界**：若 Redis 离线且队列正好塞满 256 个不同 `uid`，后台逐项等待 500 ms 超时理论上最多需要 128 秒才能自然排空（`R2`），但 `stop()` 随时可在毫秒级取消，且内存严格有界。

### Q7：如果加一张 MySQL `outbox` 表来重试提交后未发出的 Redis 通知，能删掉 `inbox` 或周期 `SYNC` 吗？

- **30 秒参考回答**：**不能**。`outbox` 只能解决“主库提交后节点崩溃、来不及调 `PUBLISH`”这一段窗口，**完全无法**解决“订阅端（或客户端）恰在 Redis 推送瞬间断开 Pub/Sub 或 TCP 连接”造成的丢失。因为 Redis Pub/Sub 本身不存储历史，客户端重连后依然必须靠持久化 `inbox` 和定期/重连 `SYNC` 补齐。
- **深入解释**：`outbox` 适合在“亚秒级送达率要求极高且不能依赖高频率空轮询”时作为增强层引入，并且仍要求消费端幂等。
- **源码/测试证据**：[docs/03-delivery.md](../03-delivery.md)、[decisions.md](../adr/decisions.md) D05。
- **下一层追问与边界**：相比 `outbox`，先测增大 `SYNC` 批量/长轮询往往投入产出比更高；一切架构升级必须基于真实空查 QPS 和尾延迟测量。

## 4　现场手写或画图

### 题 1（任务卡必考）：画出“提交后、通知前故障”的恢复路径，并估算广播放大与空轮询成本

- **题目与前提**：节点 A 与 B 共用 MySQL 主库和单频道 Redis `relay.v1.changed`。甲连 A 发消息 $K$，要求画出：A 提交事务后尚未返回 `STORED` 且尚未发布提示即崩溃/Redis 断线，甲重连 B 重发 $K$，乙最终只收到一条的完整恢复路径；并给出 $N$ 节点广播放大公式及 $M$ 台在线设备（默认 5.5 s 周期）的空查 QPS 估算。
- **失败判据**：把 Redis 当成必须成功的步骤；重发时更换 `cid`；遗漏乙端在无提示下的 `timer`/重连 `SYNC`；把估算说成实测吞吐。

**参考解答**（作答前请先遮住）：

```mermaid
flowchart LR
    A1["甲连 A 发 SEND_DM(cid=K)"] --> A2["MySQL 事务 COMMIT (messages + inbox)"]
    A2 --> A3["故障: A 崩溃 / Redis 离线<br/>无 STORED、无 PUBLISH"]
    A3 --> B1["甲从本地 pending 保留原 cid=K"]
    B1 --> B2["甲改连节点 B 重发 K"]
    B2 --> B3["B 查 uq_messages_sender_cid 命中原载荷<br/>返回原 STORED(mid=M)"]
    A3 --> C1["乙未收到 CHANGED"]
    C1 --> C2["乙周期 timer(5~6s) 或重连 SYNC(after=prev)"]
    C2 --> C3["B 读 MySQL 主库返回 PAGE<br/>乙 SQLite 同事务落地 1 条"]
    B3 -. "恢复后若再发布提示" .-> C2
```

- **广播放大**：每条有效提交触发 1 次 `PUBLISH`，Redis 将其扇出到全部 $N$ 个订阅节点（两节点时放大 `2x`，总下行推送速率约 $N \times Q_{\text{publish}}$）。
- **空轮询粗估**：在线设备 $M$、平均周期 `5.5 s`（5–6 s 抖动），全空闲估算为 $M / 5.5\text{ QPS}$（如 $M=1000$ 约 `182 QPS`，属模型估算）。

**本人作答区（待填写，建议另存 `docs/learning/M07-personal.md`）**：`[待本人独立作答]`

### 题 2（核心并发代码）：手写 C++17 有界合并队列 `HintQueue`

- **题目与前提**：实现类 `HintQueue`，构造参数为容量上限 `limit`，提供 `Result push(int64_t uid)`（返回 `wake / queued / merged / full / closed`）、`std::optional<int64_t> pop()`、`void stop()`。
- **失败判据**：重复 `uid` 未合并；容量未在 `post` 前限制；`active_` 切换与队列判空不在同一把锁内导致丢唤醒；`pop()` 没在发起异步发布前移走 `pending_` 中的 `uid` 导致吞掉在途新提交。

**参考解答**（对照 [hint_queue.hpp](../../src/notify/hint_queue.hpp)，作答前请先遮住）：

```cpp
class HintQueue {
public:
    enum class Result { wake, queued, merged, full, closed };
    explicit HintQueue(std::size_t limit) : limit_(limit) {}

    Result push(std::int64_t uid) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) return Result::closed;
        if (pending_.count(uid)) return Result::merged;
        if (pending_.size() >= limit_) return Result::full;
        pending_.insert(uid);
        order_.push_back(uid);
        if (active_) return Result::queued;
        active_ = true;
        return Result::wake;
    }

    std::optional<std::int64_t> pop() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (order_.empty()) {
            active_ = false;
            return std::nullopt;
        }
        auto uid = order_.front();
        order_.pop_front();
        pending_.erase(uid);
        return uid;
    }

    void stop() {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        order_.clear();
        pending_.clear();
    }

private:
    const std::size_t limit_;
    std::mutex mutex_;
    std::deque<std::int64_t> order_;
    std::unordered_set<std::int64_t> pending_;
    bool active_ = false, closed_ = false;
};
```

**本人作答区（待填写，建议另存 `docs/learning/M07-personal.md`）**：`[待本人独立作答]`

## 5　复习安排

- **当日**：完成 M07-B 双终端手测，用自己的话在 90 秒内口述“双连接 + `HintQueue` + `PushBuffer` + 30 秒降级补拉”。
- **第 3 天**：遮住文档重画“跨节点正常提示 + 掉线降级 + 恢复”时序图，并复述 r1 `D1` 分片缺陷为什么会发生。
- **第 7 天**：一次一题自测 Q1–Q7，重点练习手写 `HintQueue` 并能说清为何 `pop()` 先删 `pending_`、为何不把在线状态作为写库依据。
- 本人原答、疑问修正与待掌握项建议记录到 `docs/learning/M07-personal.md`；简历表述须待本人验收并确认真实贡献后再整理。
