# M11 面试复习资料（审核后）

- **模块**：M11（性能对照、发布与面试）
- **最终 PASS 候选（完整 Git 哈希）**：`11ba24bc8e978792608deb15ba1b4ec97908dffc`（分支 `feat/m11-performance`，基线 `f9cf2dcb2e9f73f40db6a838e2c82dbe0660ed82`）
- **独立审核报告**：[M11-r1.md](../review/M11-r1.md)（裁决 `PASS`，0 项确认 P0/P1/P2 缺陷）
- **实测范围说明**：已通过 agy 独立实测（离线自检、独立 Release 压测构建与洁净 `cmp`、M11 专项 `3/3` 与 20 客户端 60 秒 M11-B 实验、`relayim_m10` Debug `63/63` / Release `59/59` / M09 回退 `mid=3606`、`CE-1`/`CE-2`/`CE-3`/`pool_tsan`）以及 `artifacts/M11/run-20es9ud1` 39600 条样本独立复算；默认 ASLR 下 TSan 启动存在映射冲突（`build/tsan/dependency_probe` 5 次中 4 次 `rc=66`）。**不含** 50/100/200 并发阶梯、容量极限、周期扫描、群扇出、MySQL/Redis 自身 CPU/RSS、跨机网络、数据库高可用、真实 CI 配置与本人 M11-B 验收记录。

## 1　一页速记

- **解决的问题**：先用逐键集合对账保证“不丢不重不乱序”，再在同环境可重放条件下对照提示开关与收件人热点对双端点延迟、空查率和锁等待的影响，并保持普通发布二进制零观测污染。
- **核心设计**：① 同一压测进程 `monotonic_ns` 分别衡量 `首次发送 -> STORED` 与 `首次发送 -> 接收端 SQLite 提交`，事后经 SQL `(sender, cid) -> (uid, mid)` 对齐（允许先落地后确认）；② `bench_observe` 用 `REPEATABLE READ` 只读一致性快照 + 反向 `JOIN` 抓集合外副本，`results.py` 校验多重集、游标连续性与小样本分位门槛（P95 ≥ 20，P99 ≥ 100）；③ 3 轮 × 3 场景轮换矩阵，完整保留全部 9 份样本与 `send_lag`/`unsent`/`unfinished`；④ 仅 `bench_server` 编译 `RELAYIM_BENCH_METRICS` 注入无锁 `PoolMetrics`，常规 `relay-server` 逐字节一致。
- **关键 API**：`PoolMetrics::timed` / `record_max`、`MySqlRuntime::async_acquire`、`bench_observe`、`Window` / `produce` / `consume`、`reconcile` / `check_inbox` / `distribution` / `summary`、`verify_lab`。
- **常见坑**：① 只看 QPS 提升忽略错误率、未完成请求和尾延迟；② 只对比“发送总数 == DB 总数 == 本地总数”，漏掉一丢一重、错投第三人或序号互换；③ 把收到 `CHANGED` 或解码 `PAGE` 当成落地；④ 用极小样本硬算 P99；⑤ 把单虚拟机固定 40 条/秒闭环数据吹成“生产极限容量”。
- **30 秒讲述参考稿（参考草稿，待本人亲测确认，勿直接当作本人经历）**：
  > “在 RelayIM 的 M11 模块，我搭了可重放的双节点私聊对照基准：先用 `REPEATABLE READ` 只读快照和反向 `JOIN` 逐键对账 `(sender, cid) -> (uid, mid)` 和逐账号连续 `seq`，确保 3 轮 9 次共 39600 条消息零丢失、零重复、零错序。然后在同一虚拟机、20 客户端、40 条/秒固定负载下，仅通过编译期隔离的 `bench_server` 统计连接池等待：开启跨节点 Redis 提示后，接收端落地 P99 从 `897–904 ms` 降到 `47–51 ms`，代价是空查升到 `10 次/秒`；改为单热点收件人后，InnoDB 行锁等待从 `0` 升到 `3835–3870` 次，落地 P99 升到 `80.7–82.6 ms`。所有普通发布产物逐字节无埋点。”
- **90 秒讲述参考稿：一次真实故障 + 一次被数据校准的选择（参考草稿，待本人确认）**：
  > **先讲真实故障定位**：我们在 M10 的基线回放里遇到过一个很典型的排空漏洞——客户端发完 `SEND_DM` 正在等数据库头行锁时写队列是空的，进程收到 `SIGTERM` 会直接关闭连接导致 `EOFError: truncated frame`，服务端却打印 `active=0 bytes=0`。后来加上 `waiting_` 在途业务状态和 `SessionDirectory::when_empty()` 锁外栅栏，确保回复写完再停池、超时只记未决 `cid`，才真正守住确认边界。
  > **再讲被数据校准的选择**：到了 M11，一开始容易直觉认为“把提示全开了，查询量从 900 暴涨到 4500 次，接收端 B 的连接池压力一定会变大”。但三轮九次实测打脸了——B 池平均等待反而从 `~3.1 ms` 降到了 `~0.58 ms`。原因在于关提示时 10 个接收端都在同一 `125 ms` 相位集体 `SYNC`，突发并发 `10 > max_size=4` 导致排队；开提示后 4400 次查询被消息到达打散，瞬时竞争反而小了。同时，如果把全部流量打给单一热点收件人，`inbox_head` 行锁等待立刻跳到 `3835–3870` 次、落地 P99 升到 `80.7–82.6 ms`。所以我们的结论不是盲目追求低延迟或高 QPS，而是保留“提示加速 + 定时兜底”，并诚实标注单虚拟机 40 条/秒的适用边界。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|吞吐（QPS）与尾延迟（P99）|排队系统中利用率逼近饱和时队列长度非线性爆炸，平均延迟看似平稳但 P99 陡升|[docs/testing/M11-report.md](../testing/M11-report.md)、[bench/results.py](../../bench/results.py#L64-L89)|只报 QPS 或均值，掩盖超时、错误率和尾部卡死用户|
|闭环压测与 Coordinated Omission|闭环客户端在慢响应时会自然推迟下一跳发包，导致“看似发送少、延迟低”的失真|[bench/load.py](../../bench/load.py#L41-L55)（记录 `planned_ns`/`send_lag`/`unsent`）|不记录计划与实发偏差，把系统卡顿期间漏发的请求隐身掉|
|`CLOCK_MONOTONIC` 单调时钟|不受 NTP 校时或系统墙钟回拨影响，适合测同进程时间间隔|[bench/load.py](../../bench/load.py#L28-L35)、[bench/pool_metrics.hpp](../../bench/pool_metrics.hpp#L19-L22)|跨主机直接相减墙钟，算出负延迟或毫秒级假抖动|
|最近秩百分位与小样本门槛|`rank = ceil(n * p / 100)`，无插值直接取排序样本；样本过少时尾分位退化为最大值|[bench/results.py](../../bench/results.py#L5-L12)（P95 ≥ 20，P99 ≥ 100）|用 10 个样本声称“P99 = 12 ms”，统计学上毫无意义|
|InnoDB 热点行锁争用 vs 序号空洞|同一行的 `SELECT ... FOR UPDATE` 强制串行化，吞吐受事务持有时长限制；但免锁自增 `mid` 会引发并发提交跳读|[docs/03-delivery.md](../03-delivery.md)、`hot-on` 行锁 `3835–3870` 次|为消除锁等待直接改用 `mid` 做同步游标，导致稳定漏消息|
|集合/多重集对账 vs `COUNT(*)`|总数相等无法区分“丢 A 重复 B”、“A/B 串收件人”或“序号互换”|[bench/observe.cpp](../../bench/observe.cpp#L46-L51)、[bench/results.py](../../bench/results.py#L31-L61)|压测脚本只断言 `sent == db_count == local_count`，放过严重数据损坏|

## 3　面试官常见提问及追问

### Q1（基础）：为什么 QPS 提高或达标未必更好？看一份压测报告应该按什么顺序判断？

- **30 秒回答**：因为牺牲正确性、丢掉慢请求或打爆尾延迟都可以“刷出”漂亮 QPS。正确的判读顺序是：① 先看错误率、超时、未发（`unsent`）、未完成（`unfinished`）与逐键对账是否零丢失零重复；② 再看 P50/P95/P99 与 `pending_peak`、`send_lag`；③ 最后结合资源（CPU/RSS/锁等待/池等待）和成本（空查/秒）判断吞吐是否健康。
- **深入解释**：例如在 RelayIM 中，如果去掉 `inbox_head` 行锁、甚至取消 `COMMIT` 等待，吞吐数字肯定更漂亮，但会出现漏读与假确认；在闭环发包器里，如果只统计成功响应的样本而不列 `unsent` 和 `unfinished`，故障期间被堵住的请求会直接消失。M11 的 `run.py` 直接在断言层把 `issues`、`failures`、`unsent`、`unfinished` 设为硬门禁，全部为 `0` 才允许比较延迟。
- **源码 / 测试证据**：[bench/run.py](../../bench/run.py#L52-L62)、[bench/results.py](../../bench/results.py#L64-L89)、[docs/testing/M11-report.md](../testing/M11-report.md)。
- **下一层追问与边界**：为什么三轮结果必须全部保留、不能挑最好的一轮？因为虚拟机共享宿主机调度与页缓存，单轮极值可能受偶然无干扰掩盖真实抖动；报告波动范围才能评估稳定性。

### Q2（基础）：为什么延迟计时必须用单调时钟，且接收端落地不能在收到 `CHANGED` 或解码 `PAGE` 时停表？如果“先落地后确认”怎么办？

- **30 秒回答**：系统墙钟会受 NTP 校时跳变，必须用 `monotonic_ns` / `steady_clock`。接收端拿到 `CHANGED` 只知道“可能有新消息”，解码 `PAGE` 也还没落盘，只有 SQLite 事务提交（`inbox.apply()` 返回）后重启才不丢，所以必须在此刻停表。若接收端先提交而发送端后读到 `STORED`，就先各自记时，事后用 SQL `(sender, cid) -> (uid, mid)` 对齐，不能假定事件先后。
- **深入解释**：`bench/latency_demo.py` 专门构造了“解码 `PAGE` 后延后 80 ms 再调用 `inbox.apply()`”以及“第二行跳号触发整页回滚”两组反例：前者验证落地中位数覆盖这 80 ms 等待，后者验证回滚后 `landed_ns` 为 `null` 且本地零残留。`CE-2` 更在真实双节点 `bench_server` 上人为暂缓读取 `STORED`，实测 `landed_ms = 10.884 ms < stored_ms = 16.112 ms`，`reconcile()` 照常精确配对。
- **源码 / 测试证据**：[bench/latency_demo.py](../../bench/latency_demo.py#L58-L82)、[bench/load.py](../../bench/load.py#L106-L111)；独立反例 `CE-2`。
- **下一层追问与边界**：如果压测客户端和接收端以后真的部署在两台物理机上，还能直接相减两边的 `monotonic_ns` 吗？不能，`monotonic_ns` 只在同一台主机内核时钟域内可比；跨机需要结合 PTP/NTP 误差界评估或改用单机发起+回环观测（RTT 折半估算需注明误差）。

### Q3（项目追问）：为什么“发送总数 == 主库总数 == 客户端本地总数”不能证明正确性？M11 怎样揪出等量丢失重复、错投第三人、序号互换和 `UNKNOWN` 提交？

- **30 秒回答**：总数会互相抵消——比如丢了消息 41 但重复写入消息 42，总数还是 2。M11 在只读一致性快照里拉取完整 `(sender, cid, uid, mid)` 与 `(uid, seq, mid)`，用集合差集、多重集长度差、游标连续性校验和反向 `JOIN` 抓出全部五类异常，并对 `UNKNOWN` 单独记 `unknown_committed` 而不伪造 `stored_ns`。
- **深入解释**：① **等量丢失与重复**：`len(inbox) - len(set((uid, mid)))` 揪出 `duplicate`，`expected - deliveries` 揪出 `missing`；② **错投第三人**：`bench_observe` 不只按接收者列表查 `inbox`，还从 `messages.sender_id` 反向 `JOIN inbox`，名单外的第三人副本也会输出触发 `sql_extra`/`sql_no_head`；③ **序号互换**：`set(sql["inbox"]) ^ set(local["inbox"])` 对称差直接抓出同 `(uid, mid)` 但 `seq` 不同的错配；④ **`UNKNOWN` 提交**：如果 `stored_ns` 为 `None` 但主库查到了 `(sender, cid)`，记 `unknown_committed += 1` 且保留原 `stored_ns=None`，不伪造确认时延。
- **源码 / 测试证据**：[bench/observe.cpp](../../bench/observe.cpp#L46-L51)、[bench/results.py](../../bench/results.py#L15-L61)、[bench/test_results.py](../../bench/test_results.py)；独立反例 `CE-1`（含 `u2 <-> u3` 交叉错投且 `UNKNOWN` + `target_id` 同步错写）。
- **下一层追问与边界**：为什么 `bench_observe` 必须开启 `START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY`？否则查询 `messages` 和查询 `inbox` 之间若正好有事务提交，会造成虚假的 `sql_missing` / `sql_extra`。

### Q4（项目追问）：结合三轮九次实测数据，解释提示开关与热点写入分别带来了什么变化？为什么不能把热点延迟增量 100% 归因于单一锁？

- **30 秒回答**：固定 1 秒同步周期时，开跨节点提示把落地 P99 从 `897–904 ms` 降到 `47–51 ms`，代价是空查从 `0` 升到 `10 次/秒`；B 池均值反而从 `~3.1 ms` 降到 `~0.58 ms`，因为打散了同相位突发。切到单热点收件人后，`inbox_head` 锁等待从 `0` 飙升到 `3835–3870` 次，落地 P99 升到 `80.7–82.6 ms`、空查升到 `14 次/秒`；但因活跃接收设备数和分页合并度同时变化，不能将增量 100% 归给单一锁。
- **深入解释**：
  - `uniform-off`：`STORED` P99 `43.09–44.39 ms`，落地 P99 `897.27–903.52 ms`（绝大部分耗在等 1 秒 `SYNC` 周期），`B.pool_count=1420`。
  - `uniform-on`：新增 4400 次跨节点提示（`A` 发 `4400`、`B` 收 `4400`、失败 `0`），落地 P99 降了约 94%；采样 `SYNC` 从 `900` 升到 `4500`，其中 `3600` 次对应消息、`900` 次对应 `10 次/秒` 空查，B 节点 CPU 从 `0.69–0.88%` 升至 `3.76–4.08%`。
  - `hot-on`：所有消息压到 `targets[0]`，`Innodb_row_lock_waits` 从 `0` 变 `3835–3870` 次（累计 `13.8–15.2 s`）；因单人一次 `SYNC` 合并多条消息，提示触发查询反而降至 `~1080` 次。但因为“实例级锁计数”混合了所有锁且活跃收件人数从 `10` 变 `1`，严谨归因只能说“与热点头行串行化高度吻合”。
- **源码 / 测试证据**：[docs/testing/M11-report.md](../testing/M11-report.md)、`artifacts/M11/run-20es9ud1`（经 agy 独立复算一致）。
- **下一层追问与边界**：如果要做真正严格的单因素热点归因，可以怎么改进实验？补查 `performance_schema` 锁表定位具体表和索引，并控制接收端活跃设备数或对比不同批大小的锁等待变化。

### Q5（项目追问）：`bench_server` 中的 `PoolMetrics` 如何保证多线程异步回调安全、无锁更新峰值且零污染普通 Release `relay-server`？

- **30 秒回答**：通过独立 CMake 可执行目标 `bench_server` 私有定义 `RELAYIM_BENCH_METRICS` 并重新编译 `mysql_runtime.cpp`，普通 `relay-server` 不编这段代码、逐字节一致。生命周期上 `metrics` 是 `MySqlRuntime::State` 成员，被所有异步回调持有的 `shared_ptr<State>` 保活，析构时才打印汇总；计数用 `std::atomic`，峰值用 `compare_exchange_weak` 无锁更新。
- **深入解释**：`MySqlRuntime::async_acquire` 先做 `pending < max_pending` 的 CAS 准入；拒绝路径直接返回 `false`，不调用 `metrics.timed()` 也不触发回调。已准入的请求在 `timed()` 里保存 `start = steady_clock::now()`，回调执行前计算纳秒差值并累加。由于 `State` 只有在最后一个在途回调销毁后才析构，因此不存在悬空 `this` 和输出数据竞争。
- **源码 / 测试证据**：[CMakeLists.txt](../../CMakeLists.txt#L409-L418)、[bench/pool_metrics.hpp](../../bench/pool_metrics.hpp)、[src/storage/mysql_runtime.cpp](../../src/storage/mysql_runtime.cpp#L39-L73)；`CE-3`（`ASan+UBSan`）与 `pool_tsan`（`TSan`）验证通过。
- **下一层追问与边界**：为什么 `bench_server` 统计到的 `pool_peak` 有时会是 `10` 而 `max_size=4`？`pool_peak` 统计的是“同时等待申请连接的请求数”（上限 `max_pending=32`），包括已经 `asio::post` 到 strand 尚未执行、以及在 `async_get_connection` 队列中等待的申请，不是池内活跃连接数。

### Q6（综合追问）：为什么不能把 40 条/秒、落地 P99 ~50 ms 写成“单机极限容量”？怎么推到容量拐点或设计 CI 门禁？

- **30 秒回答**：因为当前实验是单虚拟机共享宿主机资源、固定 40 条/秒且 0 排队积压（远未打满 CPU/连接池/磁盘），同时没有测 MySQL/Redis 自身资源和跨机 RTT。找容量拐点应改为逐级加压（如 20 → 50 → 100 → 200 客户端），观察 `unsent`、`error_ratio`、`pending_peak`、`pool_peak` 与 P99 拐点；CI 门禁则分层——PR 必跑离线正确性与常规回归，独占runner 串行跑故障与小矩阵。
- **深入解释**：M11 报告里 A 节点 CPU 仅 `~7%`、B 节点 `~4%`、RSS `~13 MiB`，说明远未到服务端算力极限，且未启用独立客户端机器。在 CI 上，由于性能绝对耗时易受共享虚拟化噪声干扰，门禁应以“正确性集合核对 0 差异、0 未完成、0 故障回归失败”作硬拦截，性能数值仅在独占同规格机器上做基线趋势比对。
- **源码 / 测试证据**：[docs/review/M11-handoff.md](../review/M11-handoff.md#ci-方案与边界)、[docs/testing/M11-report.md](../testing/M11-report.md)。
- **下一层追问与边界**：如果要在当前环境下把 1 核或 4 线程压到瓶颈，除了加客户端，还可以先扫哪个变量？可以测组 B（1/5/15 秒同步周期）与组 D（2/8/32 人小群写扇出，观察持锁时间放大效应）。

## 4　现场手写或画图

### 练习 A：手写无插值最近秩 `distribution()` 与能捕获“等量丢失+重复 / 序号错配”的核对核心

- **前提**：输入 `samples`（纳秒列表）、`expected`（预期 `(uid, mid)` 集合）、`snapshot`（含 `inbox: list[(uid, seq, mid)]` 与 `heads: dict[uid, int]`）。
- **要求**：① `distribution()` 实现向上取整最近秩并保护 P95 ≥ 20、P99 ≥ 100；② `check_inbox()` 同时检测 `duplicate`、`missing`、`extra`、`gap`、`no_head`。
- **失败判据**：只用 `len(inbox) == len(expected)`；用浮点 `int(n * 0.99)` 取索引；小样本硬返回最大值作为 P99；漏检 `head` 与实际 `1..head` 序列不等。
- **本人解答**：*（待本人遮住参考答案独立完成后填写至 `docs/learning/M11-personal.md`）*
- **参考解答**：见 [bench/results.py](../../bench/results.py#L5-L28)。

### 练习 B：手写 C++17 无锁 `record_max` CAS 循环与 `PoolMetrics::timed` 包装器并画出 `shared_ptr<State>` 保活析构顺序

- **前提**：类内有 `std::atomic<std::uint64_t> count_{0}, total_{0}, longest_{0}, peak_{0};`，异步层通过 `std::shared_ptr<State>` 驱动 `pool.async_get_connection`。
- **要求**：写出 `record_max` 与 `timed()`，并画出“业务调用 `async_acquire` → `post` 到 `strand` → `pool` 回调 → `~MySqlRuntime()` → 最后一个回调完成 → `~PoolMetrics()`”的生命期时序。
- **失败判据**：`record_max` 用非原子 `if (c > v) v = c;`；在 `~MySqlRuntime()` 里直接打印汇总（此时可能仍有在途回调）；忘记 `std::move(handler)` 造成多余拷贝或值悬空。
- **本人解答**：*（待本人独立完成后填写至 `docs/learning/M11-personal.md`）*
- **参考解答**：见 [bench/pool_metrics.hpp](../../bench/pool_metrics.hpp#L13-L43) 与 [M11.md 第 2 节](M11.md#c-压测观测与-python-统计模块关系图)。

## 5　复习安排

- **当天**：用 90 秒脱稿口述“为什么只看 QPS 与总数会出错 + 开启提示后 B 池均值反而下降的原因”。
- **第 3 天**：遮住答案重画双端点计时时序图（含“先落地后确认”）与 `reconcile()` 集合门禁流程图，核对 [M11.md](M11.md)。
- **第 7 天**：一次一题自测 Q1–Q6，并动手完成练习 A 与练习 B。
- **诚信边界**：本人原答、疑问与纠错另存 `docs/learning/M11-personal.md`（不覆盖本文件）；简历表述必须等待本人亲测 M11-B、确认个人理解与真实贡献后再定稿，不得把单机对照数夸大为生产容量。
