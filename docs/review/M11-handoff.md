# M11 第 1 轮开发交接

- 分支 `feat/m11-performance`，模块起始基线 `f9cf2dcb2e9f73f40db6a838e2c82dbe0660ed82`。开工时 HEAD、main、origin/main、feat/m10-fault-deploy 相同。M10 本人验收及合并祖先核对见[手册](../testing/M11.md)。
- 目标为可复跑的双节点私聊对照和逐键核验。协议 v1、迁移 008 与现有部署方式沿用。本人授权增加仅压测构建启用的池计时点，用于观察 `MySqlRuntime::async_acquire` 从接受申请到回调的等待。候选待本人提交，由 agy 读取实际 HEAD。

## 变更与入口

|文件|开发事实|
|---|---|
|[CMakeLists.txt](../../CMakeLists.txt)|常规四预设注册两项离线 M11 用例。无 sanitizer 的 Release 提供观察器。显式 `RELAYIM_TEST_BENCH=ON` 另建 `bench_server` 并注册串行 `bench_matrix`。|
|[mysql_runtime.cpp](../../src/storage/mysql_runtime.cpp)、[pool_metrics.hpp](../../bench/pool_metrics.hpp)|仅 `bench_server` 重新编译带私有宏的运行时。计数器随池状态持有，包装一次已接纳的回调，未接纳请求走原有返回路径。回调执行前以单调时钟记录等待。状态析构时汇总，取样开销也在压测内。|
|[latency_demo.py](../../bench/latency_demo.py)、[test_results.py](../../bench/test_results.py)|最小 Demo 走协议解码与真实 SQLite 回滚，验证延后 80 ms 的边界和缺失样本。核对器反例覆盖逆序、错误映射、等量丢失与重复等。|
|[run.py](../../bench/run.py)、[lab.py](../../bench/lab.py)|核对实验环境、建独占锁、轮换三种组合、写入本地脱敏文件。复用 M07 私有 Redis、注册夹具与 v1 帧编解码，核对实际登录节点和进程退出计数。|
|[load.py](../../bench/load.py)|每条连接归一个线程。发送前写临时待发箱，关联 rid、cid、mid。接收端使用 `Inbox.read_reply` 和 `inbox.apply`，在整页事务成功后记时，再独立打开本地文件核对。每秒采样进程资源。|
|[observe.cpp](../../bench/observe.cpp)、[results.py](../../bench/results.py)|Boost.MySQL 只读快照、锁计数和按键比对。检查额外收件人、主库与本地游标、完整序号映射。未知结果按已提交事实关联，保留原响应缺失。|
|[README](../../README.md)、[手测索引](../testing/manual.md)、[实验规范](../testing/lab.md)、[M11 手册](../testing/M11.md)、[实测报告](../testing/M11-report.md)、本交接、[进度](../../tracking/status.md)|重建、运行、复算、复测留空、部署和回退入口。|

## 复审要点

1. 首次发送后，`STORED` 和接收端提交可能互换先后。脚本先独立记录，最后通过 SQL 对齐。将 `PAGE` 解码或提示时间当作落地会漏计本地等待，演示中的延后检查可捕获该错误。
2. 两种开关条件均固定 1 秒定时器和 125 ms 初始偏移。所有接收连接只在 B，发送只在 A。关闭提示时两个进程都省略 Redis 参数，开启时等待两份订阅，再核对实际提示触发。按连接串行请求，记录计划与实发差。每轮全新账号，保留每次结果。
3. 核对 `(sender,cid)` 到 `(uid,mid)`，逐设备核对 `(uid,seq,mid)`。唯一集合与实际行数共同约束重复。即使总数相同，错误收件人、互换序号和重复会导致非零退出。接收端原始文件自动清理，复审可按手册从 JSON 独立重算。
4. 池观测覆盖排队、建连及失败回调。立即拒绝的申请没有回调，因而不计入。峰值是同时等待的申请数，包括已投递但尚未执行的申请。客户端未收 `STORED` 的在途请求峰值以及节点写字节预算各有不同口径。
5. 复跑请使用独立构建目录，先确认回环端口和对应 Compose 项目。M10 故障回归包含停库动作，M11 性能对照独占另一套主库。两个阶段串行，手册给出配置、构建、各条测试、排空和清理命令。

## 复跑入口与证据

在工程根目录用 [M11-B](../testing/M11.md#m11-b-重建与双节点实验) 配好工具链、`m11_build`、三项 M11 环境变量和专用 Compose 主库。以下是最小 Demo、构建与对照的实际入口。手册还给出初始化、冒烟、常规回归、故障回放、独立复算和清理命令。

```bash
python3 -B bench/latency_demo.py
python3 -B bench/test_results.py -v
cmake --preset release -B "$m11_build" -DRELAYIM_TEST_BENCH=ON
cmake --build "$m11_build" --parallel 1 --target db_migrate relay-server bench_observe bench_server
ctest --test-dir "$m11_build" -L '^M11$' --no-tests=error --output-on-failure
python3 -B bench/run.py --build "$m11_build" --scenario matrix --clients 20 --bursts 4 --warmup 20 --seconds 90 --drain 30
```

- 最小 Demo 退出 0。延后组落地中位数 82.017 ms，跳号组保留 1 份 STORED、0 份落地，游标为 0。核对器首次缺模块退出 1，补齐后 8/8、退出 0。沙箱内 socketpair 写入曾返回 EPERM，按当前用户权限在沙箱外复跑原协议自检和 13 项计划回归均退出 0。
- 独立 Release 构建与 M11 专项 3/3 均退出 0。20 客户端冒烟、正式矩阵均退出 0。9 次各 4400 条，含预热共 39600 条，重启专用主库后按原账号复查也与保存的 SQLite 行及游标一致。采样 32400 条，未发、错误、未完成、缺失、重复均为 0。每次计划负载 40 条/秒。详见[逐轮报告](../testing/M11-report.md)和本地 `artifacts/M11/run-20es9ud1`。
- 同一 1 秒周期下，均匀写的落地 P99 从关闭提示时的 897.27–903.52 ms 降到开启后的 47.19–51.20 ms。每轮 90 秒内 SYNC 从 900 次增至 4500 次。开启提示时改成热点写，落地 P99 为 80.70–82.56 ms，每轮实例行锁等待 3835–3870 次。保留原有同步兜底，优化变量是跨节点提示开关。
- 常规四预设配置、构建与 M11 离线专项 2/2 均退出 0。Debug、ASan、进程级 `setarch x86_64 -R` TSan 全量各 63/63，Release 59/59，均退出 0。默认 TSan 原生启动探针报映射错误，0/1，CTest 退出 8。新增路径 ASan + UBSan 热点专项和普通 Release 入口各核对 24 条，均退出 0。回退前后同键 `mid=3289` 各一份，退出 0。两套实验容器已停止，保留配套卷。[构建、故障与清理记录](../testing/M11.md#开发实测)
- 覆盖单机双节点、20 客户端、私聊对照 A 和 C。未测更高并发阶梯、容量极限、周期扫描、群扇出、多机距离与高可用。UBSan 仅覆盖专项新增编译路径，TSan 默认启动环境仍受限。

## CI 方案与边界

常规任务优先运行四预设的模块离线测试和已有回归。具有专用回环、Docker、Nginx stream 和缓存镜像的独占执行机可串行运行故障回归，再切换至 M11 实验栈运行三项专项。保留失败日志和脱敏 JSON，按缺失、额外投递、重复及未完成数判定正确性。性能对照使用同一资源配额并保留每轮指标，当前虚拟机样本只作为复现基线。实际 CI 配置按约定另行授权。

**REVIEW，r1 待本人提交。** 本轮 6 个已跟踪文件、11 个新文件。本人检查并提交候选、核对工作区干净后切换 agy。独立报告、正式学习资料、本人复测和放行待完成。
