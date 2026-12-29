# M10 第 1 轮开发交接

分支 `feat/m10-fault-deploy`，模块起始基线 `c89a0cf422648c6314efd324e49870cdffed81f3`。r1 候选待本人提交。开工时 pwd 与 Git 根均为 `/home/zxs/桌面/RelayIM`，只有 M10 READY，工作区干净。HEAD、main、本地 origin/main 与 feat/m09-groups 均为上述基线，`git merge-base --is-ancestor feat/m09-groups main` 退出 0。M09 [审核 PASS](M09-r1.md) 和[本人放行](../testing/M09.md#本人记录)均对应 ccc14ec，候选之后仅归档七个文档和状态文件。未联网刷新远端引用，未做 Git 写操作。

## 范围与验收

1. 同一 TCP 入口有两个独立节点，故障后重新建立连接和身份，以原发送键查回结果，接收端按 seq 恢复。
2. 发布入口由独立 Nginx stream 与前台脚本组成。服务端仅调整 ServerApp、Listener、Session、SessionDirectory 的停机协调。
3. 已经开始的业务请求在排空窗口内可完成一次响应。禁止在排空中重新启动读链。保留已有的单写、字节预留、strand、确认提交后才能 STORED 等约束。
4. 未改协议、数据表、CLI、持久化、通知策略、既有断点或可靠性承诺。无 CI、压测、MySQL 高可用或公网部署。
5. 先断言代理不会迁移旧连接，再用真实头行锁复现基线在等待 SQL 时提前 EOF。其余判据包括停机前后 SQL 可见性、通知降级、提交不明、停库无假确认、发布节点无钩子。

## 变更清单与源码入口

|文件|本轮变更与理由|
|---|---|
|[nginx.conf](../../deploy/nginx.conf)、[stream.py](../../deploy/stream.py)、[m10.sh](../../deploy/m10.sh)|固定回环 9100 转发到 9101/9102，连接失败被动摘除，独立前缀下管理 Nginx 子进程。启动和状态检查使用现有 v1 PING，另查容器、Redis 和双订阅。复用 lab.yml 的项目隔离与本机已有 stream 模块，无须拉镜像或重载系统服务。|
|[main.cpp](../../src/app/main.cpp)、[listener.hpp](../../src/net/listener.hpp)、[listener.cpp](../../src/net/listener.cpp)|信号触发 Listener::stop，在监听 strand 关接入、取消重试、通知会话，监听关闭后登记最后一个会话离开的回调。Redis 与数据库池的停止移到回调内。|
|[session_directory.hpp](../../src/net/session_directory.hpp)、[session_directory.cpp](../../src/net/session_directory.cpp)|when_empty 与 remove 共用目录锁。即使最后一个会话先注销也能执行收尾，锁外调用。收集超时未决发送键，join I/O 线程后统一输出。|
|[session.hpp](../../src/net/session.hpp)、[session.cpp](../../src/net/session.cpp)|await_result 和 complete_reply 标明暂停读链的业务窗口，覆盖认证、发送、同步、好友和群请求。排空中只接受既有请求的回包。计时器到期记录仍等待业务结果的发送 cid。|
|[CMakeLists.txt](../../CMakeLists.txt)|显式选择 RELAYIM_TEST_FAULT，依赖 RELAYIM_TEST_MYSQL。注册串行 M10 测试、独立 fault_lock。只有存在 Debug 专用 dm_test_server 时才注册三项提交断点场景。|
|[demo.py](../../tests/fault/demo.py)、[run.py](../../tests/fault/run.py)、[lock.cpp](../../tests/fault/lock.cpp)|最小双进程 Demo，验证专用库配置和映射、子进程回收、MySQL 停启、在途排空与截止时间。独立 SQL 观察器查询配置或持锁等待特定 uid 的语句到达。|
|[replay.py](../../tests/fault/replay.py)、[unknown.py](../../tests/fault/unknown.py)、[rollout.py](../../tests/fault/rollout.py)|F01、F02、F03、F06、普通节点和发布回退实验。复用 M05 的发送屏障、观察器和 M07 的 Redis 与 PTY 夹具。|
|[手册](../testing/M10.md)、[手测索引](../testing/manual.md)、[故障判据](../testing/lab.md)、本交接、[进度](../../tracking/status.md)|可复制的准备、复跑、SQL 与本地核对、失败诊断、停机、回退与实测记录。|

## 取舍与复审重点

- 应用级 PING 可证明收发，不能证明主库可写。使用本机 Nginx 的 stream 模块、应用节点与 Unix 套接字 Redis，Compose 只负责专用 MySQL。避免为了容器桥接把仅监听回环的应用节点改为对外监听。代价是启动分为多个前台进程。代理按新连接选择后端，拒绝连接时可换节点，已连接后失去响应仍需客户端超时、重连、重登。没有在服务协议添加特殊指令。
- 基线的 Session::begin_drain 只看写队列。消息还在等主库时队列为空，客户端提前 EOF。现在检查 waiting_ 与队列，排空期间保留原定时器截止时间。异步页仍先预留再 post，已关闭或 stop 的会话丢弃迟到回调。提示走原 send 门控。最后一帧写回后才关闭。复审可重点检查等待期间已有提示写完成、超时与迟到结果相撞、最后一次 remove 先于 when_empty 的顺序。
- 会话排空超时仅终止等待，不保证已交给数据库的事务回滚。实测头行稍后解锁仍提交了一份。已知业务结果但对端未读到回包也要按原键查证。日志只记录排空期限到达时仍等待发送结果的 cid，不能当作客户端待发账本。计时器和 SQL 的期限独立，不能把 drain-ms 当作进程整体退出上限。
- F01、F02 以 cid 和阶段选择 M05 专用节点的 [屏障](../../tests/message/commit_barrier.hpp)，只对目标子进程等待 SIGSTOP。F01 先锁头行等原租约释放再查库。F02 先证明乙在 Redis 停止且甲尚未重试时能靠定时器收到，再经 B 查回同一 mid。恢复后实际登录 A，以乙看到新键 source=hint 作为跨节点快速路径的证据。
- F03 复用提交前断点，恢复 A 前令回环转发夹具丢弃下一次数据库回程并关连接。夹具不解析 TLS 内容。单发送者、无其他业务流量，要求同时拿到 UNKNOWN 和独立主库已提交的证据，再查同键。这个用例固定验证已提交分支。F01 单独验证未提交回滚，未将二者混作同一次故障。
- 无声跳过依赖会掩盖故障。run.py 核对三个环境变量和 Compose 发布端口，错配时在运行迁移和停库前失败。只在明确选择的专用实验环境中运行。F10 的 finally 重启该容器并重新核对映射。禁止并行运行不同预设和手测。

## 复跑入口

先按 [M10 手册](../testing/M10.md) 准备当前 shell、实验卷和工具。最小实验用 `python3 -B tests/fault/demo.py`，先后观测 A、B、原 A，停 A 后原 B 和新 B。完整开发复跑入口如下。

```bash
cmake --preset debug -DRELAYIM_TEST_MYSQL=ON -DRELAYIM_TEST_FAULT=ON
cmake --build --preset debug --parallel 1
docker compose -p relayim_m10 -f deploy/lab.yml up -d --pull never --wait mysql
test "$(docker compose -p relayim_m10 -f deploy/lab.yml port mysql 3306)" = "127.0.0.1:33340"
build/debug/db_migrate db/migrations
ctest --preset debug -L '^M10$' --no-tests=error --output-on-failure
ctest --preset debug --no-tests=error --output-on-failure
python3 -B tests/fault/run.py --case committed-before-reply
```

实际失败样本、各预设退出码、SQL 和 SQLite 结果、Release 回退、清理与未覆盖范围见[实测记录](../testing/M10.md#开发实测)。本机忽略目录 artifacts/M10 保存本轮日志，审核可按手册用新账号独立复现。

## 结果与交接

- M09 基线在头行等待时提前 EOF，退出 1。修复后期限内只收到原 SEND_DM 的 STORED，期限外只记录未决键，两种正常停机均在夹具限时内退出，active 和 bytes 归零。F10 两次返回 TEMPORARY、BUSY，均有旁路 PONG，重启后同键一份。
- M10-B 实际联合演练 362、363、364。故障键重试前已提交，乙在 Redis 停止后 3.945 秒靠定时器补齐，B 重试仍为 363。恢复 A 与 Redis 后新键由提示拉取。SQL 及本地核对均退出 0。F03 独立三轮均返回 UNKNOWN、查证已提交、原键恢复。Release 双终端 B → A 重试仍为 726。回退到 M09 两轮分别验证 361 和 725，均为一份。
- 四预设构建退出 0。Debug、ASan 和进程级 `setarch x86_64 -R` TSan 均为 M10 7/7、全量 61/61，Release 为 4/4、57/57，以上 CTest 均退出 0。默认 TSan 1/7、退出 8，五次迁移进程启动映射失败，另一次观察器 SIGSEGV，未继续默认全量。详细诊断与限制见手册。关闭两项集成开关另起干净 Release 构建，cmp 服务端退出 0。
- 未验证数据库高可用、介质故障、代理自身失效、挂起上游主动摘除、群发专用回程丢失和容量。仅用独立实验环境。容器正常停止，保留实验卷与配套目录，四端口均已释放。

**REVIEW，r1 待本人提交。** 请核对本轮 11 个已跟踪文件与 11 个新文件。本人提交候选且工作区干净后，切换 agy 读取实际 HEAD 并独立写 docs/review/M10-r1.md。审核、正式学习资料、本人复测与放行均待完成。M11 保持 WAIT。
