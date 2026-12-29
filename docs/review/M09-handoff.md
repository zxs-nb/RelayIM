# M09 第 1 轮开发交接

分支 `feat/m09-groups`，模块起始基线 `8001d137f8e42338693cab09587a1356ed85dc40`，r1 候选待本人提交。开工时 pwd 和 Git 根均为 `/home/zxs/桌面/RelayIM`，工作区干净，HEAD、main、feat/m08-friends 相同，`git merge-base --is-ancestor feat/m08-friends main` 退出 0。M08 本人放行记录对应 b16fcae，之后只有归档文件变动。本地 main 比当时的 origin/main 领先三次提交。本轮无 Git 写操作。

## 任务边界和入口

- 行为覆盖开放建群、加入、群发、离线补拉、重试及每次扇出计数。
- GroupService 负责建群和加入，SendMessage 复用私聊的键仲裁、重试和提交边界。
- 同群先锁群行，成员上限含创建者共 32。只写发送者以外的目标，按数值 uid 升序加头行锁，一次提交。
- 排除退群、邀请、管理权限、大群、全局顺序、读回执、故障部署和容量评估。
- 先复现旧节点拒绝 CREATE_GROUP、旧 CLI 拒绝混合页。验收反例涵盖非成员、满群争抢、第二人超时、加入与发送抢锁、旧键不补发。

## 变更清单

|文件|改动和理由|
|---|---|
|[006](../../db/migrations/006_chat_groups.sql)、[007](../../db/migrations/007_group_members.sql)、[008](../../db/migrations/008_group_fanout.sql)|逐文件一条可重跑建表语句。群、成员、实际发送时计划份数分开存，原 000 至 005 不变。|
|[group_service.hpp](../../src/groups/group_service.hpp)、[group_service.cpp](../../src/groups/group_service.cpp)、[membership.hpp](../../src/groups/membership.hpp)|构造注入 MySqlRuntime，建群按创建者和二进制 UUID 幂等，校验群名原始字节。加入与群发共用锁群、读成员和严格升序校验。|
|[transaction.hpp](../../src/storage/transaction.hpp)、[transaction.cpp](../../src/storage/transaction.cpp)|跨 M03。Statement::then 支持在最后一步锁定读后生成一次后续步骤，Transaction::advance 在回调完成后才扩容，沿用原截止时间、连接、回滚与提交错误处理。静态步骤继续走原 require。|
|[send_message.hpp](../../src/message/send_message.hpp)、[send_message.cpp](../../src/message/send_message.cpp)、[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp)|跨 M05。区分目标的类型。共用查键、插入和逐目标 deliver，新增 group_plan，提交后带出本次目标。群拒绝也复查历史键，避免并发同键已成功却报错。|
|[command_parser.hpp](../../src/protocol/command_parser.hpp)、[command_parser.cpp](../../src/protocol/command_parser.cpp)、[parser_test.cpp](../../tests/message/parser_test.cpp)|跨 M01/M05。增加 GroupCommand，将私聊专用命令改为 SendCommand，白名单区分 to 和 gid，原私聊用例额外断言 group 为假。|
|[main.cpp](../../src/app/main.cpp)、[listener.hpp](../../src/net/listener.hpp)、[listener.cpp](../../src/net/listener.cpp)、[session.hpp](../../src/net/session.hpp)、[session.cpp](../../src/net/session.cpp)|会话装配。LabAuth 持有服务到工作线程退出，建群和加入复用 authenticated_request，群发复用已登录发送路径。仅在确认后调用目录 committed，逐 uid 复用 M06/M07 现有通知。|
|[CLI main.py](../../clients/cli/main.py)、[groups.py](../../clients/cli/groups.py)、[outbox.py](../../clients/cli/outbox.py)、[inbox.py](../../clients/cli/inbox.py)|建群和加入、重登后按原键重试、群发复用 pending、混合页原子落盘。history 显示群号，不打印正文。|
|[CMakeLists.txt](../../CMakeLists.txt)、[demo.py](../../tests/groups/demo.py)、[local.py](../../tests/groups/local.py)、[tcp_test.py](../../tests/groups/tcp_test.py)、[observe.cpp](../../tests/groups/observe.cpp)|relayim_groups、group_observe 和 M09 标签。三客户端最小 Demo、离线、真实 TCP/PTY、竞态和锁故障。外部观察器使用独立连接，无新增节点故障开关。|
|[认证夹具](../../tests/auth/mysql_test.cpp)、[私聊夹具](../../tests/message/mysql_test.cpp)、[好友夹具](../../tests/friends/schema.cpp)|迁移断言更新至 008，隔离重建库按外键顺序清理。保留 004 → 005 路径，新增 005 → 008 并检查旧账号和头行。|
|[协议](../../contracts/protocol.md)、[存储](../../contracts/storage.md)、[手册索引](../testing/manual.md)、[M09 实测与本人手册](../testing/M09.md)、本交接、[进度](../../tracking/status.md)|兼容性、核对 SQL、观察输出、复测和串行交接。|

## 实现取舍与复审重点

1. 先查主库发送键。相同键的 kind、target_id、body 必须完全相同。命中历史群发时不读群成员、不重新提示。gid 与 uid 可以同值，私聊禁止自发的条件只适用于 dm。建群的键独立。建群冲突走无变化更新取得群锁，比较二进制群名后再幂等写创建者，代价是重试可能消耗自增号。
2. 分两次租借读取成员再执行写入会在中间释放群锁。改为在原事务根据锁定结果生成有界 SQL，成员上限使群发最多 97 条业务语句（锁群、读成员、消息、计数、31 组三步投递）。每个 Statement 拥有绑定值，扩展时只复制成员编号，未跨回调保存 rows_view。禁止在消息与 inbox 写入之间插入任何会改变 LAST_INSERT_ID() 的操作。
3. 每次群发多写一行 group_fanout，能独立核对“当时计划几份”和“实际写了几份”。仅按当前人数计算会受后来加入影响。任何后置条件失败都不能交付成功。仅 messages 插入重复且回滚确认才按原发送键查证。锁错误沿用最多两次重试，提交结果不明保留 UNKNOWN。
4. 建群和加入复用原有帧预留与 strand 处理。发送确认回调先通知，之后只把状态和 mid 随 rid、cid 发回原会话 strand。提示仍可能丢失，客户端靠 SYNC 的 seq 和本地事务恢复。旧 CLI 不接受含群消息的页面，需先升级再开放群发。

## 证据和复跑

[手册](../testing/M09.md)提供准备、构建、全部实际命令、故障与失败样本、退出码、本人操作和清理。隔离实验库为 relayim_m09 的 MySQL 8.4.13（127.0.0.1:33339），本地忽略日志在 artifacts/M09/。按手册启动专用库并导出变量后，可用以下命令复跑。

```bash
cmake --preset debug -DRELAYIM_TEST_MYSQL=ON
cmake --build --preset debug --parallel 1
build/debug/db_migrate db/migrations
python3 -B tests/groups/demo.py build/debug/relay-server
ctest --preset debug -L '^M09$' --no-tests=error --output-on-failure
ctest --preset debug --no-tests=error --output-on-failure
```

- 升级 005 → 008 只应用 3 版，再执行应用 0 版。空库路径由 auth_mysql 覆盖。基线 Demo 在 CREATE_GROUP 收到 BAD_REQUEST，旧本地混合页抛 InvalidPage，均退出 1。新实现三连接两次群发的收取数为 0、2、1，旧键返回原 mid。
- Debug 全量中两人争最后一席，总人数 32，双连接同键发送一条、31 份。加入先拿群锁写 2 份，发送先拿群锁写 1 份。外部事务阻塞第二位目标，确认第一位头行仍被锁定，再等到业务超时。观察器等群行解锁后验证整组回滚，原键重试两人都从 seq=1 开始。
- 9101 独立 PTY 演练 gid=34、mid=178，收件份数 0、1、1、0。双节点附加演练 gid=85、mid=507，B 两个客户端均有提示，甲改连 B 重试未补发。开发演练不代填本人验收。
- 未单独模拟群发 COMMIT 响应丢失、数据库崩溃或大规模并发，复用旧发送链和事务的既有错误回归。待本人送审后由 agy 独立复核。未生成正式学习、图或面试资料。

## 状态

**REVIEW，r1 待本人提交。** 四套构建均退出 0。M09 各 7/7，Debug、ASan、进程级 `setarch x86_64 -R` TSan 全量各 54/54，Release 全量 53/53，均退出 0。默认 TSan 模块 1/7、退出 8，启动期映射受限，未在默认方式下继续全量。详细耗时和诊断见[预设结果](../testing/M09.md#预设结果与限制)。

最终复跑增强版 Debug 模块及 gid=34 的 SQL 核对通过。专用容器已停止，卷和配套目录保留。本人检查 24 个已跟踪文件的差异和 13 个新文件，提交候选且工作区干净后切换 agy，由 agy 读取实际 HEAD 并写 docs/review/M09-r1.md。本人复测和放行待填，M10 保持 WAIT。
