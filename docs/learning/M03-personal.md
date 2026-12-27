# M03 个人学习笔记

对应 [agy r1 审核通过的候选](../review/M03-r1.md) `c2e0b6581dfc3befd898ae6cf238eacf9bf12aad`。

## 本人复测与放行

2026-12-28，本人确认 [M03-B 双终端核对通过](../testing/M03.md#本人记录)，明确放行 M03（因 Codex 额度不足，归档文件由本人终端脚本核对后落盘）。

## 本人原答

待本人补充口述原答。以下为应本人授权整理的参考回答。

## 为什么不能把三条 SQL 各自交给连接池执行？

**面试短答**

MySQL 的事务状态（`START TRANSACTION`、未提交写入、会话隔离级别、行锁、`LAST_INSERT_ID()`）全部绑定在单条物理连接上。如果把同一事务的三条 SQL 各自交给池执行，并发时可能落到不同连接，既无法保证原子提交和回滚，还会把未结束的事务遗留在原连接上污染后续请求。因此必须由同一个 `Transaction` 持有单一 `pooled_connection` 租约，串行跑完隔离级别设置、`START TRANSACTION`、全部语句及 `COMMIT`/`ROLLBACK`，结束后统一重置归还。

**对应代码与验证**

- [Transaction 状态机](../../src/storage/transaction.cpp#L20-L110) 在 `acquired()` 接管唯一 `lease_`，单连接每次最多一条在途 SQL，直到 `finish()` 执行 `lease_ = {}` 触发 `COM_RESET_CONNECTION`。
- [事务回滚与复租测试](../../tests/db/db_tests.cpp#L91-L128) 验证第二条写触发 `1062` 唯一冲突回滚后，第一条写入不可见，且同一 `CONNECTION_ID()` 下一次租借时 `@@autocommit = 1`、隔离级别恢复为 `REPEATABLE-READ`、用户变量已清空。

## 池、租约与请求对象的引用及析构顺序是怎样的？

**面试短答**

`MySqlRuntime` 持有 `shared_ptr<State>`，`State` 拥有外层 `strand` 与 `boost::mysql::connection_pool`；每次在途操作由 `shared_ptr<Transaction>`（`shared_from_this()`）保活，并独占成员 `pooled_connection lease_`；而 `pooled_connection` 内部又持有指向池底层实现 `pool_impl` 的 `shared_ptr`。正常完成时：`Transaction::finish()` 先执行 `lease_ = {}` 将连接归还给 `pool_impl` 做异步重置，再调用上层 `handler_`，回调退出后最后一个 `shared_ptr<Transaction>` 析构；即便外部提前调用 `runtime.stop()` 或销毁 `MySqlRuntime`，也只会取消排队等待者而不会强关已租出的连接，`pool_impl` 会由在途 `lease_` 一直保活到事务收尾归还后才最终析构。

**对应代码与验证**

- [MySqlRuntime 共享状态与 stop](../../src/storage/mysql_runtime.cpp#L15-L53) 用 `shared_ptr<State>` 与原子 `stopping` 管理池生命周期。
- [独立审核反例 CE2](../review/M03-r1.md) 在 2 笔在途事务持有租约期间连续调用 `runtime.stop()`，验证等待者收到 `unavailable` 而在途事务正常提交并安全释放。

## 锁定读超时取消后，为什么不能在原连接立即补发 ROLLBACK？对端长持行锁时连接池靠什么恢复？

**面试短答**

`asio::cancel_at` 只取消客户端本地的异步读写（返回 `asio::error::operation_aborted`），MySQL 服务端线程可能仍阻塞在 InnoDB 行锁等待中，或已在同一 TCP/TLS 流上发回上一条 `SELECT` 的结果集包。此时若在原连接立即补发 `ROLLBACK`，会导致 MySQL 串行协议流与包序号失步。`Transaction` 通过 `boost::mysql::is_fatal_error(ec)` 将 `operation_aborted` 识别为致命连接错误，跳过 `ROLLBACK`，直接通过 `lease_ = {}` 交由连接池重置；若对端持续持锁不放导致 `COM_RESET_CONNECTION` 无响应，连接池依靠 `pool_params::ping_timeout` 超时主动关闭旧物理连接（触发服务端回滚未提交写入）并重连新物理会话恢复服务。

**对应代码与验证**

- [Transaction::advance、fail 和 finish](../../src/storage/transaction.cpp#L43-L110) 仅在 `active_ && !mysql::is_fatal_error(ec)` 时发起独立 2 秒期限的 `ROLLBACK AND NO CHAIN NO RELEASE`。
- [锁定读取消回归用例](../../tests/db/db_tests.cpp#L130-L143) 与 [独立审核报告 R2 / 反例 CE3b](../review/M03-r1.md) 验证取消前的插入行数为 `0`，且在对端长持行锁、`ping_timeout = 300ms` 下连接池按期重连新 `CONNECTION_ID()`。

[技术文档](M03.md) · [面试资料](M03-interview.md)
