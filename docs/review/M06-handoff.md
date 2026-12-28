# M06 第 1 轮开发交接

**REVIEW，r1 待本人提交。** 分支 `feat/m06-sync-recovery`，模块基线 `3b95bc4affd66a2a2b85d4e1cc2093171ebdf6ec`。开工检查路径为 `/home/zxs/桌面/RelayIM`，工作区干净，HEAD、main 和 feat/m05-direct-message 一致。前一分支是 main 的祖先，M05 [本人放行](../testing/M05.md#本人记录)和 [r1 独立报告](M05-r1.md)已归档，d8b5a77 到基线只有文档及进度差异。本地 main 比本地跟踪引用 origin/main 领先两次提交。未执行 fetch 或其他 Git 写操作。由本人检查并提交候选，agy 读取真实 HEAD 对比上述基线，另写 docs/review/M06-r1.md。M07 仍 WAIT。

## 文件与职责

|路径|本轮变化和接入原因|
|---|---|
|[command_parser.hpp](../../src/protocol/command_parser.hpp)、[command_parser.cpp](../../src/protocol/command_parser.cpp)|新增 Sync 值对象。共用严格十进制解析，只有 after 接受零。复用帧、版本、rid、深度及重复键检查。|
|[main.cpp](../../src/app/main.cpp)、[listener.hpp](../../src/net/listener.hpp)、[listener.cpp](../../src/net/listener.cpp)、[session.hpp](../../src/net/session.hpp)、[session.cpp](../../src/net/session.cpp)|认证节点注入 SyncInbox。按连接身份启动读取，复用 M02 写队列和目录。M05 发送结果确认后触发本机提示。|
|[sync_inbox.hpp](../../src/message/sync_inbox.hpp)、[sync_inbox.cpp](../../src/message/sync_inbox.cpp)|单页查询、错误映射和 PAGE 字节预算。复用 M03 的异步主库租约，未改动事务框架和迁移。|
|[main.py](../../clients/cli/main.py)、[inbox.py](../../clients/cli/inbox.py)、[outbox.py](../../clients/cli/outbox.py)|CLI 的 sync、history、status，登录、定时和提示触发。增加本地原子落地。发送、认证及 PING 等待应答时也要接收异步提示。|
|[CMakeLists.txt](../../CMakeLists.txt)、[tests/sync](../../tests/sync)、[cli_test.py](../../tests/auth/cli_test.py)|注册三项 M06 测试。early_mid.cpp 与 reverse.py 控制反序提交，tcp_test.py 验证真实协议、分页和 CLI，local_test.py 注入 SQLite 中断，triggers.py 以回环对端控制响应。M04 离线终端替身增加可等待描述符和登录后的空页，保留原认证与回显断言。|
|[协议](../../contracts/protocol.md)、[存储](../../contracts/storage.md)、[总手册](../testing/manual.md)、[M06 手册](../testing/M06.md)、本交接、[进度](../../tracking/status.md)|记录兼容性、本轮实际命令、证据和人工检查入口。|

## 复审重点

1. **读取边界。** Session::sync 暂停当前读链，使用 strand 上的 uid。SyncInbox::start 绑定 uid、after、limit+1，按 (uid,seq) 范围读取并按 mid 关联正文。一次异步只读事务复用现有超时和错误处理，多承担一次事务控制开销。排队满为 BUSY，其余读失败为 TEMPORARY。成功后才访问结果视图，返回拥有全部数据的字符串。回调在 post 之前预留两级字节预算，回到原 strand 核对弱引用、登录身份和状态后才入队并恢复读链。
2. **字节预算。** page 先对带空数组、空 next 和 more=false 的信封计费。按实际序列化项、分隔符和十进制位数逐项累加，true 比 false 少一字节。取第一个放不下的项之前的连续前缀。不能返回空页 more=true。只按实际返回的尾序号续查。测试用同一批消息和仅差一字节的 rid 卡住上限。
3. **本机提示。** Session::direct_message 的存储完成回调在确认 stored 后按目标 uid 取弱引用快照，离开目录锁后调用 send。发送者离线仍能提示，旧键重试允许重复提示。每个目标沿用原预算和慢连接关闭策略。未提交、失败或 UNKNOWN 不发成功提示。没有 Redis、跨节点目录或服务端设备进度。
4. **恢复。** 一个 CLI 进程只维护一次连接和登录，重连重新启动并交互登录，不保留口令。登录后同一线程串行收发，select 等待键盘、socket 和单调时钟。默认每页 20 条，空闲 5 至 6 秒补拉，more 或在途新提示触发续查。旧 rid 的 PAGE 丢弃。协议缺口和可重试错误保留原游标，定时重试并在连续失败时报警。隐藏输入、待发退避或长时间网络等待会推迟循环，周期不构成硬时限。不同设备使用不同 profile。
5. **本地验证。** inbox.apply 验证页元数据，用 BEGIN IMMEDIATE 重新读进度。旧范围逐字段比较，新行同时约束 seq 和 mid，任何错误整页回滚。只在事务成功后显示统计，history 读落地记录。M05 的 pending 保留。仅接收本阶段私聊，未引入群聊、历史清理或发送方跨端历史。

## 最小复现和证据

按[手册](../testing/M06.md)准备独立实验库。先跑 `python3 tools/delivery_model.py`，再执行下列 Demo。小 mid 的测试事务在取得自增值后经管道等待。另一发送者通过普通节点完成 SEND_DM，第一次 SYNC 只看到大 mid。随后允许小 mid 的事务更新头行并提交，再按 seq 读取。该测试专用写入只用于控制先后顺序，无服务端故障开关。需要新账号和空收件箱，由脚本生成。

```bash
timeout 20s python3 -B tests/sync/reverse.py build/debug/relay-server build/debug/sync_early_mid
```

开发者实测、失败样本、预设结果和未测项见[手册实测记录](../testing/M06.md#开发者实测)。调试日志只放在忽略目录 artifacts/M06。独立审核请先检查剩余磁盘空间，使用独立忽略构建目录并串行使用实验库。本人复测、放行及 agy 最终学习资料均未代填。
