# M10 思考题与复测笔记

对应候选 `6403356db722f1d2185ec792fa9aff88829aff77`。[agy r1 PASS](../review/M10-r1.md) · [受托复测记录](../testing/M10.md#codex-受托复测)

## 排空超时后，能认定 `SEND_DM` 已回滚吗？

**Codex 受托代答。不能。** `drain_timeout pending_cid=...` 记录的是会话排空期限到达时，服务端还在等这个发送请求的结果。此前入队的 `CHANGED` 即使先写完，`waiting_` 仍为真，写队列变空也会继续等业务回调。150 ms 到期时会话记录 `cid`、关闭 TCP，迟到的结果无法再经旧连接回复。日志在 I/O 线程收尾后打印，反映的是当时的会话状态。`CHANGED` 无业务键，只触发收件人补拉。[会话写回与排空](../../src/net/session.cpp#L337) · [超时记录](../../src/net/session.cpp#L55) · [进程收尾](../../src/app/main.cpp#L117)

事务已经租借了另一个连接，并在私聊事务内插入 `messages` 后等待目标的 `inbox_head` 锁。会话计时器与 SQL 期限独立。如果锁在事务期限内解除，事务仍可递增 `last_seq`、写入 `inbox` 并提交。如果 SQL 先失败，则按事务状态回滚或断连清理。若 `COMMIT` 已发出但响应丢失，仍须查证结果。`active=0 bytes=0` 只说明网络资源收尾。[私聊写入顺序](../../src/message/mysql_message_store.cpp#L114) · [事务提交与清理](../../src/storage/transaction.cpp#L87)

## 客户端怎样收敛

1. 发送方保留 SQLite 中的待发记录，经代理重连并用原 profile 登录同一账号。用 `pending` 找到原 `cid`，执行 `retry <原 cid>`。重试发新 `rid`，沿用原命令、原目标和原正文。
2. 已提交时，同键回查返回原来的 `STORED(cid,mid)`。若原事务未提交，同键可正常完成一次写入。在途并发由主库的 `(sender_id,cid)` 唯一键仲裁。收到匹配的 `STORED` 后将待发记录标为 `stored`。断线或收到 `BUSY`、`TEMPORARY`、`UNKNOWN` 时保留原键，退避后重试。遇到 `IDEMPOTENCY_CONFLICT` 时核对待发记录，停止盲重试。
3. 接收方从原 profile 的本地 `after` 按 `seq` 执行 `SYNC`，核对同一个 `mid` 只出现在一条收件记录中。收件记录和新游标在同一笔 SQLite 事务中提交。提示丢失时由重登、手动或定时补拉恢复。[协议约定](../../contracts/protocol.md#m05-私聊提交) · [本地存储与事务约定](../../contracts/storage.md#m05-私聊迁移和原子写入)

## 运维怎样核对

1. 用发送方账号对应的 `sender_id` 和原 `cid` 作为关联键，记录节点、停机时间和锁等待情况。日志里的 `cid` 单独使用无法区分不同发送方。先确认原事务结束，再从主库查已提交结果。实验库可用 `build/debug/dm_observe <sender_uid> <receiver_uid> <cid>`，它先等待头行锁，再输出计数，省去正文。
2. 对照 `messages` 确有一条该键的私聊、目标正确，再按 `mid` 检查 `inbox` 在正确收件人名下恰有一份，核对该行 `seq` 和 `inbox_head.last_seq`。头行已被后续消息推进时，以目标消息所在的收件行确认。若原事务仍在等锁，一次主库读到零行只能说明目前看不到已提交记录。事务收尾后仍为零，可让客户端用原键重试并再次核对。计数或目标异常时保留证据并调查事务路径。
3. 滚动维护先摘除待停节点，确认剩余节点能接入、主库可用，再观察排空超时、锁等待和未决键。按维护预算和锁等待情况设置排空窗口，给已接收请求留出回包时间。事务结果仍以主库和原键查询为准。[SQL 核对](../../contracts/storage.md#自测时的只读核对) · [实验观察器](../../tests/message/observe.cpp#L18)

## 本人记录

2026-12-29，本人确认受托复测通过并放行 M10，要求本篇保留 Codex 代答标识。[本人验收原文](../testing/M10.md#本人记录)
