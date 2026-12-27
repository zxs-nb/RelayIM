# M00 第 1 轮开发交接

- 分支 `feat/m00-toolchain`，实现基线 `d0e8df1c643a4e3ae55d1461614c6e68b32fd0c6`。开工时工作区干净，进度为 READY。
- 轮次 r1，首次送审。候选待用户提交，agy 请读取届时真实 HEAD 并在 `docs/review/M00-r1.md` 记录完整哈希。
- 目标为 C++17 核心依赖的离线编译、链接、运行与反例验证。无业务服务、协议或存储修改，无真实数据库和网络访问，无 CI 部署或新模块实现。

## 变更与入口

|变更|职责和观察点|
|---|---|
|[CMakeLists.txt](../../CMakeLists.txt)、[CMakePresets.json](../../CMakePresets.json)|配置、构建、测试四组同名入口，Boost 来源、目标编译选项、库依赖与 CTest 标签|
|[probe.cpp](../../tests/m00/probe.cpp)|Boost.Test 入口。`post_and_json` 检查延迟执行和 JSON 往返，`charconv_round_trip` 对 42.5 双向转换并检查错误和结束指针，`http_request` 核对 Beast 方法、目标和 HTTP 版本|
|[mysql.cpp](../../tests/m00/mysql.cpp)、[redis.cpp](../../tests/m00/redis.cpp)|`mysql_pool_offline` 移交池参数，`redis_request_offline` 创建连接并编码 PING。均检查执行器归属，Redis 另核对完整请求字节|
|[negative.py](../../tests/m00/negative.py)、[漏链工程](../../tests/m00/link/CMakeLists.txt)、[main.cpp](../../tests/m00/link/main.cpp)|A 拒绝旧版，C 让同一解析调用分别漏链和恢复。开关只存在于独立夹具|
|[构建说明](../toolchain.md)、[复测手册](../testing/M00.md)|本机来源、缓存、编译选项、调试入口、命令、实测和限制|
|[README](../../README.md)、[本机工具链](../local-toolchain.md)、[测试总入口](../testing/manual.md)、[进度](../../tracking/status.md)|更新 M00 入口，区分开工前外部验证与本仓库实测，记录基线和交接状态|

## 实现取舍和最小 Demo

构建后可在仓库根单独观察回调路径。开发者运行退出 0，四个检查都通过。该命令只作演示，全套用例另跑。

```bash
build/debug/dependency_probe --run_test=post_and_json --log_level=all --color_output=no
```

- `post(io, [calls] { ++*calls; })` 按值持有计数器的共享所有权。入队后仍为 0，当前线程执行 `run()` 返回 1，计数变为 1，经 `serialize` 和 `parse` 后仍为整数 1。只在一个线程执行，无跨线程计数保证。
- 数据库探针各有独立 `io_context`，先构造上下文，连接对象先析构。不调用 `async_run`、获取连接或发请求。`pool_params` 内可持有不可复制的 SSL 上下文，因此显式 `std::move`。分开翻译单元降低同时实例化模板的内存压力，Redis 只编译一份实现。
- 在主目标直接去掉某个链接项可能被其他目标的传递依赖补齐。C 使用仅依赖头文件的小目标，明确观察到 JSON 解析符号缺失，另起目录恢复验证。A 使用真实旧版包配置，匹配请求和被拒版本。首次尚无根 CMakeLists 时 A 退出 1，缺少工程的错误未被当成预期版本失败。
- 额外缓存反例在新目录执行 `cmake --preset debug -B "$(mktemp -d build/m00-cache.XXXXXX)" -DRELAYIM_BOOST_PREFIX=/usr -DBoost_DIR=/opt/relay-deps/boost-1.92.0/lib/cmake/Boost-1.92.0`，使用独立 CMake，退出 1，报 `Boost path outside /usr`。避免已有缓存让反例错误通过。

## 验证和交接边界

在 Ubuntu 24.04.4、G++ 13.3.0、CMake/CTest 4.5.2、Ninja 1.13.2、Boost 1.92.0 上按[手册](../testing/M00.md)的命令先跑 `-L M00` 再跑全量。Debug 配置和单任务构建均 0，模块 3/3（退出 0），探针含 5 个 Boost.Test 用例。全量在默认沙箱因 socketpair 受限为 5/7（退出 8），Bubblewrap 无网络环境复跑 7/7（退出 0）。既有回归含文档检查、11 个 Python 单测、投递模型与帧自检。旧调度程序及其自动化套件依项目边界不调用。

Release 模块 3/3。ASan 默认沙箱中泄漏检查受限，无网络隔离复跑 3/3。Release 与 ASan 的无网络全量回归也均为 7/7（退出 0）。TSan 编译链接成功，运行时映射错误，模块 2/3（退出 8），空程序对照亦失败。此项待兼容环境验证，未得出线程安全结论。未做外部服务、原始安装包来源或后续业务验证。

状态为 REVIEW。等待用户检查差异、提交 r1 并切换 agy。独立审核、PASS 后的技术学习和面试资料、本人复测与验收均待完成。
