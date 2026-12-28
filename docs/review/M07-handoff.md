# M07 第 2 轮开发交接

分支 `feat/m07-cluster`，模块起始基线 `97073ef688bd929f11e1029fed68ce4feb50fb16`，r2 候选待本人提交。开工时 pwd 和 Git 根均为 `/home/zxs/桌面/RelayIM`，工作区干净。HEAD、main、本地跟踪引用 origin/main、feat/m06-sync-recovery 均为基线，上一分支对 main 的祖先检查退出 0。前一候选 `925b5470123e7442b1df474b9db1e06198c31b6c` 的 [PASS](M06-r1.md)、[本人放行](../testing/M06.md#本人记录)和学习资料已归档，候选到基线只含文档和进度。未 fetch 或执行 Git 写操作。

## r2 返修范围

返修起点为 r1 `3026e18ece734c3dad23e9289498204b109ee33f`，唯一父提交为模块基线，返修前工作区仅有 [agy 的 r1 原报告](M07-r1.md)（CHANGES）。[逐项答复](M07-r1-reply.md)单独保存。请将原报告和答复一同纳入 r2。

- D1 只修改 `src/notify/redis_notifier.cpp` 的订阅响应暂存与消费。发布、会话写链、客户端、数据库及契约均未改变。
- `tests/cluster/cluster.py` 和 `CMakeLists.txt` 加入受控分片、同批错误用例，真实 Redis 事务突发从 32 提高至 128，B、C 严查重订阅。三个定向用例在 r1 失败，在修复后通过，见[复现与结果](../testing/M07.md#r2-开发者实测)。
- 文档增量为 r1 原报告、答复、本交接、M07 手册和进度表。下表覆盖从模块基线开始的整个 M07。

## 文件和边界

|文件|变化及接入理由|
|---|---|
|[main.cpp](../../src/app/main.cpp)|装配节点名、可选 Redis 套接字、启动取消和退出统计。默认仍为 A，省略套接字不创建 Redis 对象，保留原 PING 及单节点模式。|
|[session.cpp](../../src/net/session.cpp)、[session_directory.hpp](../../src/net/session_directory.hpp)、[session_directory.cpp](../../src/net/session_directory.cpp)|登录返回节点名。将原本机提示移入目录，使已确认提交和外来提示复用同一分发路径。|
|[redis_notifier.hpp](../../src/notify/redis_notifier.hpp)、[redis_notifier.cpp](../../src/notify/redis_notifier.cpp)、[hint_queue.hpp](../../src/notify/hint_queue.hpp)|发布、订阅、合并限流、校验、错误计数和停机。|
|[CMakeLists.txt](../../CMakeLists.txt)、[redis_impl.cpp](../../src/notify/redis_impl.cpp)、[M00 探针](../../tests/m00/redis.cpp)、[工具链说明](../toolchain.md)|探针与服务端需链接相同的 Boost.Redis 实现，只编译一次 src.hpp。保留原探针断言，普通节点与原 Debug 测试节点使用相同装配入口。|
|[main.py](../../clients/cli/main.py)、[inbox.py](../../clients/cli/inbox.py)|指定节点、核验 LOGGED_IN、固定周期实验、长周期心跳保活和 PAGE 触发来源。|
|[m07.sh](../../deploy/m07.sh)|使用现有 lab.yml 启动独立 MySQL，运行两个回环节点与无 TCP 的 Redis，查看健康和订阅数。现场只有 mysql:8.4 镜像，本机已安装 Redis 7.0.15。选用独立进程和私有套接字，避免下载镜像、共享系统服务或暴露 Redis 端口。|
|[queue.cpp](../../tests/cluster/queue.cpp)、[cluster.py](../../tests/cluster/cluster.py)、[CLI 测试夹具](../../tests/auth/cli_test.py)|M07 六个 CTest。复用 PTY 的隐藏输入及回显检查，仅为夹具增加可选 CLI 参数。|
|[v1 契约](../../contracts/protocol.md)、[总手册](../testing/manual.md)、[M07 复测](../testing/M07.md)、本交接、[状态](../../tracking/status.md)|兼容性、复现与交接。|

没有迁移或新客户端帧，未改动主库事务、pending、收件箱进度或重试语义。仅同机双节点，不做跨主机部署、Nginx、好友、群聊、持久通知队列或提交窗口联合故障注入。若要退回单节点，停止实验进程，保留配套卷与 profile，按 M06 方式启动不带 Redis 配置的节点。M07 实验库仍需使用 M07 的三个环境变量。

## 复审入口与不变量

1. `Session::direct_message` 的完成回调只在 stored 时调用 `SessionDirectory::committed`。发送端离线不取消提交后的提示。先通知本机，再把目标 uid 交给发布入口。无须本机有收件人，也不等待 Redis 应答。UNKNOWN、冲突和回滚不走此路径。通知不判断投递结果。
2. `notify_local` 拒绝非正 uid，避免 snapshot(0) 的全量语义。目录锁只保护快照，释放后逐一锁定弱引用。CHANGED 使用原 Session::send 的两级预算和单写链。Redis 回流只调用此函数，避免重新发布。本机也可能看到重复提示，代价是额外空查。单个频道仅含 uid，广播量随订阅节点数增加。
3. `HintQueue::push` 在 post 前持短锁查重、检查容量、标记唯一消费者。FIFO 上限 256 个不同 uid，另有一个在途请求。pop 在发布前摘除 uid，避免新提交被较早请求合并。空队列清 active 与入队使用同一把锁。满时丢提示并计数，停机关闭入口并清空。没有按请求无限排队或持锁回调。
4. `RedisNotifier::Impl` 两条连接分别使用自己的 strand。setup 默认 HELLO 3，订阅连接另用 request::subscribe 追加固定频道。每次重连重新执行 setup。重试间隔 250 毫秒，健康检查 1 秒。PUBLISH 单次等待上限 500 毫秒，错误、Redis 错误响应、零订阅都计入 publish_failures。published 表示 Redis 返回正订阅数，不能证明目标客户端已收到。
5. `receive` 只挂一个 async_receive2。订阅连接使用同寿命的 `PushBuffer`，`current` 保留跨读块的节点，解析器只在 `on_done` 将完整响应移入 `ready`。回调只清空 `ready`，错误响应按条计数。原有 `consume` 核对 subscribe 确认、message、频道、类型和完整正十进制 int64。ServerApp 持有通知器，目录回调借用 ServerApp，通知器持有目录。信号到来时封队列，在各自 strand 上 cancel(all)，包含挂起的 receive2。退出回调不重复挂接。正常 run 自然排空并 join 后读统计。
6. CLI 的 `source` 在发起 SYNC 时确定。login、manual、timer、hint 和 more 分别表示登录、手动、到期、提示和续页。提示插入在途应答时保留 dirty，固定周期只作用于该次进程，失败仍退避。长周期每次最多等待 20 秒，心跳不会推进游标。只在本地提交后打印非空页或手动页。来源为 hint 时，结合不同接入节点、订阅统计和 mid 才能佐证跨节点。

最小实验、失败断言、命令、用例数、退出码、手测与未覆盖范围见[复测手册](../testing/M07.md)。本轮本地记录在忽略目录 artifacts/M07/r2。独立审核请先核对可用空间，使用独立构建目录、独占实验库，注意 Linux Unix 套接字路径最多 107 字节。请核对提交后的真实 HEAD、r1 到 HEAD 的修复增量及模块基线到 HEAD 的完整差异，另写 docs/review/M07-r2.md。本人复测和学习放行留空。M08 保持 WAIT。

## 补充诊断

### r2 逐字节切分

使用本地临时驱动直接包含本轮 `redis_notifier.cpp`，将 `PushBuffer` 适配器接到 Boost 1.92.0 的 `resp3::parse`。输入为频道 `relay.v1.changed`、uid 取有符号 64 位正整数上限的 66 字节 message 推送。先解析一条完整响应，重置 parser，再给第二条的前 1 至 65 字节。每个切点均断言需要更多数据且 ready 仅有第一条。取出该条并清空 ready，继续传入第二条的完整读取缓冲，由 parser 从已消费位置继续。断言新交付恰好一条、四个节点逐项一致、频道与 uid 正确且无错误。实测 `frame_bytes=66 cuts=65`，编译与执行均退出 0。临时驱动因直接包含实现文件产生匿名命名空间链接警告。该实验未计入 CTest，稳定复现入口为 `cluster_fragment`。

```bash
/usr/bin/g++ -std=c++17 -Isrc -isystem /opt/relay-deps/boost-1.92.0/include \
    artifacts/M07/r2/splits.cpp build/debug/librelayim_redis.a \
    -pthread -lssl -lcrypto -o artifacts/M07/r2/splits
artifacts/M07/r2/splits
```

### r1 发布与停机

以下是 r1 在忽略目录内的开发实验，未计入 CTest，r2 未另行重跑这些临时驱动。代码和原始日志只保留在本机。队列的稳定回归入口为 `build/debug/hint_queue`。

- 以本轮库链接临时驱动。先调用 start，在运行 io_context 之前填入 1 到 256。四个线程各交替发布 1 和 257 一千次，join 后启动四个 I/O 线程，50 毫秒时调用 stop 并 join。未启动 Redis 时连续十次均为 merged=4000、dropped=4000，程序退出 0。这个实验覆盖 post 尚未执行时的容量和取消未完成发布。
- 另在 build 随机临时目录单独启动 Redis，使用与 Demo 相同的无 TCP、无持久化参数，额外传入 `--rename-command PUBLISH ""`。仅该临时进程拒绝发布。向同一驱动传入其私有套接字，退出 0。实测 published=0、publish_failures=64、subscriptions=1。50 毫秒内失败次数与调度有关，只检查出现失败且无成功。随后结束该子进程。

```bash
/usr/bin/g++ -std=c++17 -g1 -fsanitize=thread -fno-omit-frame-pointer -Isrc \
    -isystem /opt/relay-deps/boost-1.92.0/include artifacts/M07/stop.cpp \
    build/tsan/librelayim_notify.a build/tsan/librelayim_redis.a \
    -pthread -lssl -lcrypto -o artifacts/M07/stop
for i in {1..10}; do
    timeout 4s /usr/bin/setarch x86_64 -R artifacts/M07/stop "$PWD/build/m07-lab/absent.sock"
done
```

## 交接状态

**REVIEW，r2 待本人提交。** Debug、ASan、进程级 -R 的 TSan 各 M07 6/6、全量 40/40，Release 6/6、39/39，以上退出 0；默认 TSan 映射失败，0/6、退出 8，详见[r2 开发者实测](../testing/M07.md#r2-开发者实测)。注：Codex 在完成本轮全部代码、测试与四预设全量回归并写入 `artifacts/M07/r2/` 后异常中断，本段交接状态、`tracking/status.md` 状态切回与 `stop-mysql` 清理按既有日志补齐，未改动源码与测试。本人检查、提交 r2 候选后请新开独立审核窗口由 agy 复审，报告预留 `docs/review/M07-r2.md`。未作本人验收或独立审核判断。
