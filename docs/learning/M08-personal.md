# M08 思考题与复测笔记

2026-12-29 · 候选 `b16fcaebac4c1075e85a49a4ff5b6536206e1183` · [agy r2 PASS](../review/M08-r2.md) · [受托复测](../testing/M08.md#codex-受托复测)

## 本人确认原文

> 我确认受托复测通过，认可重复接受后仍为单行，同意 M08 验收放行，答案保留为 Codex 代答。

## 去掉 200 ms 限时，4 秒后能收到错误吗？

**以下为 Codex 代答。** 不能保证。显式关闭连接用来隔离迟到的响应，200 ms 限时用来限制关闭本身的等待时间。保留关闭、只去掉限时时，最直接的现象是错误回得晚。实验中持锁 5.5 秒，原版约 4.2 秒就返回了可重试的 `TEMPORARY`，去掉限时后要等到约 5.5 秒才收到。两次都换了连接，后续查询都正确。

1. [FriendService::start](../../src/friends/friend_service.cpp#L127-L133) 给借连接 2 秒，借到后才开始计算事务的 4 秒预算。申请中的 [INSERT … ON DUPLICATE KEY UPDATE](../../src/friends/friend_service.cpp#L38-L45) 在重复键上也要等锁。此时客户端取消在途读，收到 `operation_aborted`，服务端仍可能在等行锁。
2. [Transaction::advance → fail → close_and_finish](../../src/storage/transaction.cpp#L44-L137) 将本次取消按致命错误处理。实验库[要求 TLS](../../src/app/lab.hpp#L35)。Boost.MySQL 1.92 先将连接标为 `not_connected`，发送 `COM_QUIT`，再尝试 TLS shutdown。MySQL 仍在执行前一条 SQL，可能迟迟无法处理退出请求，客户端会等待对端的 `close_notify`、连接关闭或其他错误。
3. 关闭回调持有事务，直到 `finish()` 才释放租约并调用业务回调。无独立限时，锁等得越久，错误响应和停机排空就可能拖得越久，多条连接同时遇阻还会占满池。异步等待期间 I/O 线程仍可处理其他工作。
4. r2 用 `cancel_after(200ms)` 取消迟迟未完成的关闭操作。本机 Boost 的关闭流程仍会关闭底层 TCP，归还后池的重置失败并触发重连。约 4.2 秒是本次从发请求到收响应的观察值，借连接和调度也要时间，不能承诺端到端硬上限。

## 为什么 r1 的 SELECT 没暴露 +1 错位？

r1 的致命错误分支直接调用 `finish()`，把仍可能收到旧回复的连接交回池。决定后果的是**迟到的第一个响应能否被当成重置成功**。下面假设锁在池重置超时前释放，原 SQL 成功返回。

|被取消的操作|迟到的响应|池重置时的结果|
|---|---|---|
|接受时的 [SELECT … FOR UPDATE](../../src/friends/friend_service.cpp#L47-L53)|结果集以列数开头，这条查询选了两列|重置期望 OK，`deserialize_ok` 校验失败，池重连，旧响应随旧连接丢弃。|
|申请时的 INSERT … ODKU|即使没有实际改值也可返回 OK，首字节为 `0x00`|迟到的 OK 与重置希望收到的 OK 都可以是序号 1。序号按命令重新计数，无法据此区分两次请求。|

本机 Boost 默认重置流水线先发 `COM_RESET_CONNECTION`，还会发 `SET NAMES` 设置 utf8mb4。若重置把迟到的 DML OK 当成自己的回复，设置字符集又会把真正的重置 OK 当成自己的回复。这样还剩一份 OK 没消费。下一笔事务的 `SET SESSION`、`START TRANSACTION` 和查询依次读到前一条命令的回复，查询可能把启动事务的 OK 当成零行结果。这里的“+1”指有一份旧响应排在前面，不涉及好友游标或消息序号。

源码依据为本机 Boost 1.92.0 的 `boost/mysql/impl/internal/`。关闭路径见 `sansio/quit_connection.hpp` 与 `sansio/close_connection.hpp`。重置顺序见 `connection_pool/internal_pool_params.hpp`，响应校验见 `sansio/reset_connection.hpp` 与 `sansio/set_character_set.hpp`，重连分支见 `connection_pool/sansio_connection_node.hpp`。上述包顺序由源码和[原始诊断](../review/M08-r1.md)推演，实验未抓取 TLS 明文。

## 只改变关闭策略或 SQL 的对照实验

Codex 在 M08 专用库串行启动四次 Debug 节点，每次用新账号建立一行 pending。独立事务锁住该行 5.5 秒，分别让重复申请或接收方接受阻塞。四次都收到 `TEMPORARY(retryable=true)`。解锁 500 ms 后记录连接号，独立 SQL 均确认仍有一行 pending，再由乙读取列表。

|事务实现|受阻语句|回包用时|阻塞连接 → 解锁后观察到的连接|乙的列表|
|---|---|---|---|---|
|r2 原版|ODKU|4.202 秒|286 → 291|1 行 pending/in|
|r2 仅去掉关闭限时|ODKU|5.501 秒|295 → 300|1 行 pending/in|
|换用 r1 的 transaction.cpp|SELECT FOR UPDATE|4.001 秒|304 → 309|1 行 pending/in|
|换用 r1 的 transaction.cpp|ODKU|4.003 秒|312 → 312|错误地返回 0 行|

前三组随后都能接受并查到单行 accepted。末组用 `build/debug/friend_observe 3245 3246` 再查仍为 `3245 3246 3245 pending`。若只断言“约 4 秒收到了错误”，两组旧实现都会通过。应再核对旧连接是否消失，并用已知非空的数据检查下一次查询。

本机临时驱动位于忽略目录。按[手册](../testing/M08.md#准备独立实验环境)完成 Debug 构建、启动专用库、检查端口与迁移后，依次执行 `python3 -B artifacts/M08/verify/build.py` 和 `python3 -B artifacts/M08/verify/compare.py`，本次均退出 0。对照程序仅替换 Debug 链接时的事务对象，锁读组另将[观察器](../../tests/friends/observe.cpp)的阻塞语句过滤条件改为对应 SELECT。实验没有改动候选，后两组仅复用了 r1 事务实现。每组只测一次，未测长时间持锁的上限。仓库内可重复运行的 r2 回归为 [friend_recovery](../../tests/friends/tcp_test.py#L51-L98) 和 [db_transaction](../../tests/db/db_tests.cpp#L134-L166)。

## 本人复盘

本人已确认[验收放行](../testing/M08.md#本人记录)，尚未提供独立口述、疑问或纠错。三天后复习时，试着解释为什么只测一次超时返回值和一次空列表，会让 r1 的错误实现也通过。

[技术文档](M08.md) · [面试资料](M08-interview.md)
