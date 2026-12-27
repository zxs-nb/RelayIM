# M00 面试复习资料（审核后）

- **模块**：M00（构建与依赖探针）
- **最终 PASS 候选完整哈希**：`506810554c2262e7a82e97b040cca39fc46945d5`（分支 `feat/m00-toolchain`）
- **审核报告**：[M00-r1.md](../review/M00-r1.md)（裁决：`PASS`，0 项确认缺陷）
- **实测范围与限制**：仅涵盖离线单线程构建、链接、对象构造/析构、负向反例与 TSan 环境故障排查。不包含真实网络、数据库、事务或性能指标；下列讲述稿为**参考材料**，个人实际经历与简历表述须本人复测确认后使用。

## 1　一页速记

- **解决的问题**：在同一台装有系统 Boost `1.83.0` 与独立 Boost `1.92.0` 的 Ubuntu 24.04 机器上，用 CMake 严格锁定依赖来源、关闭 GNU 扩展强制 C++17，并提供 `debug` / `release` / `asan` / `tsan` 四套预设与可自动复现的负向失败测试。
- **真实设计**：`find_package(... EXACT CONFIG REQUIRED ... NO_DEFAULT_PATH)` + `check_boost_path` 真实路径防污染 + 编译期 `static_assert(BOOST_VERSION == 109200)`；探针拆分为 3 个翻译单元（`probe.cpp`、`mysql.cpp`、`redis.cpp`）；Redis 只在一个 TU 包含 `boost/redis/src.hpp`；M00-C 用独立夹具 `tests/m00/link` 复现漏链，避免被主目标传递依赖掩盖。
- **关键 API**：`boost::asio::post` / `io_context::run`、`boost::json::serialize` / `parse`、`boost::charconv::to_chars` / `from_chars`、`boost::beast::http::request`、`boost::mysql::connection_pool(io, std::move(params))`、`boost::redis::connection` + `request::push("PING")`。
- **常见坑**：头文件存在但未链静态库导致 `undefined reference`；陈旧 CMake 缓存混用新旧 Boost；多 TU 包含 `boost/redis/src.hpp` 导致重复定义；`pool_params` 拷贝失败；内核 `7.0.0-44-generic` 默认 ASLR 下 GCC 13.3 TSan 报 `unexpected memory mapping`。
- **证据边界**：`debug` / `release` / `asan` 独立验证均为 M00 3/3、全量 7/7 退出 0；`tsan` 编译链接成功，默认运行受阻，进程级 `setarch x86_64 -R` 验证 `dependency_probe` 5/5 通过退出 0。

### 30 秒项目讲述（参考稿，个人经历待确认）

> RelayIM 的 M00 是构建与依赖探针。我们在本机同时装有系统 Boost 1.83 和独立 Boost 1.92 的环境下，用 CMake 的 `EXACT CONFIG NO_DEFAULT_PATH` 加真实路径校验函数 `check_boost_path` 和编译期 `static_assert`，锁死了 C++17 和单一依赖前缀，并配齐了 debug、release、asan、tsan 四套预设。除了验证 Asio、JSON、Charconv、MySQL、Redis、Beast 的离线编译链接和对象析构，我们还专门做了错版 Boost 和独立漏链两个自动负向测试。

### 90 秒项目讲述（参考稿，个人经历待确认）

> 开工前最大的工程风险是依赖混用和“配置过了但链接其实有问题”。所以我把 M00 做成可重复的离线门禁：第一，CMake 层面用 `NO_DEFAULT_PATH` 拒绝回退系统 Boost 1.83，再通过 `file(REAL_PATH)` 检查 `Boost_DIR`、头文件和每个导入库路径都落在 `RELAYIM_BOOST_PREFIX` 内，防止陈旧缓存或软链接越界；第二，探针代码拆成三个翻译单元降低模板展开内存压力，`boost/redis/src.hpp` 只在 `redis.cpp` 编译一次，MySQL `connection_pool` 显式 `std::move(params)` 并确保 `io_context` 先构造后析构；第三，测试不只是跑通正向用例，M00-A 用真实系统 Boost 1.83 验证配置期精准报版本错配，M00-C 建了只依赖 `Boost::headers` 的独立小工程关掉 `LINK_JSON`，确保能捕获 `boost::json::parse` 的未定义符号而不是被主目标传递依赖掩盖。另外本机跑 TSan 时遇到 `unexpected memory mapping`，我们用空 `main()` 对照实验证实是内核 7.0 ASLR 布局与 GCC 13.3 libtsan 的兼容性限制，并用进程级 `setarch x86_64 -R` 验证了探针 5/5 正常通过。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|头文件声明 vs 符号链接|编译期只需头文件里的声明生成目标文件 `.o`；链接期必须从 `.a`/`.so` 找到对应定义，否则报 `undefined reference`|[tests/m00/link/CMakeLists.txt](../../tests/m00/link/CMakeLists.txt)、[main.cpp](../../tests/m00/link/main.cpp)|只依赖 `Boost::headers` 不链 `Boost::json`，编译能过但链接失败|
|CMake 目标级传递依赖|`target_link_libraries(target PRIVATE ...)` 自动传播 include 目录、编译宏与库依赖，隔离作用域|[CMakeLists.txt](../../CMakeLists.txt#L48-L50)|用全局 `include_directories` / `link_libraries` 容易混入旧版头和隐藏的传递依赖|
|Header-only 库的单 TU 实现模式 & ODR|为了避免全工程重复编译实现代码且满足 One Definition Rule，库提供 `src.hpp` 供**一个** `.cpp` 包含并编译|[tests/m00/redis.cpp](../../tests/m00/redis.cpp#L4)（`boost/redis/src.hpp`）|在头文件或两个 `.cpp` 中同时包含 `src.hpp`，链接期报多重定义（multiple definition）|
|不可拷贝对象、`std::move` 与 RAII 逆序析构|持有内核/TLS 上下文等唯一资源的对象通常禁拷贝只许移动；同一作用域栈对象按构造逆序析构|[tests/m00/mysql.cpp](../../tests/m00/mysql.cpp#L10-L12)|拷贝 `pool_params` 编译失败；把 `io_context` 放在 `pool`/`connection` 之后声明会导致悬空执行器引用|
|ASan / TSan 与 Linux ASLR 影子内存|Sanitizer 通过固定/预期的虚拟地址区间映射 shadow memory；高熵 ASLR 或新内核布局可能超出旧版 libtsan 预期|[CMakeLists.txt](../../CMakeLists.txt#L52-L54)、[M00-r1.md](../review/M00-r1.md)|误把 `unexpected memory mapping` 当成代码 bug，或盲目关闭整个系统的 ASLR|

## 3　面试官常见提问及追问

### Q1（基础）：为什么头文件明明存在，编译也过了，最后还是链接失败？

- **30 秒参考回答**：C++ 构建分“编译”和“链接”两步。头文件只提供函数/类的**声明**，让编译器能检查类型并生成 `.o`；真正执行的函数体**定义**在静态库 `.a`、动态库 `.so` 或专门的实现翻译单元里。如果没链接对应目标，链接器就会报 `undefined reference`。
- **深入解释**：以本项目 M00-C 为例，`boost::json::parse` 的声明在头文件 `boost/json.hpp` 里，而实现编在 `/opt/relay-deps/boost-1.92.0/lib/libboost_json.a`。在独立工程 `tests/m00/link` 里保留 `Boost::headers` 但把 `LINK_JSON` 设为 `OFF`，配置与编译阶段都能通过，但链接阶段立刻报 ``undefined reference to `boost::json::parse(``。同样的机制也适用于 `Boost::charconv`、`Boost::unit_test_framework`、系统 `OpenSSL::SSL` / `OpenSSL::Crypto`，以及通过单 TU `boost/redis/src.hpp` 提供实现的 Boost.Redis。
- **源码/测试证据**：[tests/m00/link/CMakeLists.txt](../../tests/m00/link/CMakeLists.txt)、[tests/m00/negative.py](../../tests/m00/negative.py#L41-L46)；审核 `debug` 预设 `missing_link` 测试 2.09s 通过。
- **下一层追问与边界**：为什么不直接在主目标 `dependency_probe` 上去掉 `Boost::json` 做测试？因为主目标还链接了其他 Boost 组件，如果某条传递依赖把 `libboost_json.a` 带进来，漏链测试就会假失败（掩盖问题）。

### Q2（基础）：`boost::asio::post` 之后马上断言 `*calls == 1` 为什么会失败？

- **30 秒参考回答**：`post` 只是把回调提交到 `io_context` 的任务队列里，**不会在当前调用栈同步执行**。必须等 `io.run()` 真正驱动事件循环取出并执行该回调后，状态才会变化；同时要靠 `std::shared_ptr` 等机制按值捕获，保证回调执行时对象还活着。
- **深入解释**：在 `probe.cpp` 中，先断言 `*calls == 0`，再调用 `io.run()` 并断言返回值为 `1u`、随后 `*calls == 1`。这验证了 Asio 的异步派发语义。如果改为按引用捕获局部 `int calls = 0`，在真实异步服务中一旦发起函数返回、栈帧销毁，迟到的回调就会产生悬空引用（UB）。
- **源码/测试证据**：[tests/m00/probe.cpp](../../tests/m00/probe.cpp#L20-L25)。
- **下一层追问与边界**：单线程 `io.run()` 里 `++*calls` 是安全的；如果以后多个线程同时调用 `io.run()`，不加 `strand` 或原子变量会发生数据竞争吗？答案是会。

### Q3（项目追问）：CMake 已经写了 `find_package(Boost 1.92.0 EXACT ... NO_DEFAULT_PATH)`，为什么还要多写一个 `check_boost_path`？

- **30 秒参考回答**：因为 `BoostConfig.cmake` 内部还会继续查找几十个子组件（如 `boost_json_DIR`、`boost_charconv_DIR`），而且 CMake 的 `CMakeCache.txt` 会记住历史路径。单靠 `find_package` 的 `NO_DEFAULT_PATH` 防不住**陈旧缓存混用**、**软链接越界**或**用户显式传入错配 `Boost_DIR`**。
- **深入解释**：`check_boost_path` 在配置期对 `Boost_DIR`、`${Boost_INCLUDE_DIRS}/boost/version.hpp`、所有导入目标对应的 `boost_<comp>_DIR` 以及各配置下的 `IMPORTED_LOCATION_<config>` 调用 `file(REAL_PATH)` 并用 `cmake_path(IS_PREFIX ... NORMALIZE)` 检查是否严格落在 `RELAYIM_BOOST_PREFIX` 下。我们审核时专门做了 2 个反例：CE1 试图注入 1.83 的 `boost_json_DIR`，结果被 BoostConfig 1.92.0 覆盖回 1.92.0；CE4 故意同时传 `-DRELAYIM_BOOST_PREFIX=/usr` 与 1.92.0 的 `Boost_DIR`，直接触发 `Boost path outside /usr` 并退出 1。
- **源码/测试证据**：[CMakeLists.txt](../../CMakeLists.txt#L10-L39)、[M00-r1.md](../review/M00-r1.md)（CE1、CE2、CE4）。
- **下一层追问与边界**：`check_boost_path` 第 24 行把 `Boost_INCLUDE_DIRS` 当单路径拼接；如果未来某个平台返回的 `Boost_INCLUDE_DIRS` 是分号分隔的多路径列表，应该改成循环校验（审核建议 O2）。

### Q4（项目追问）：本机跑 TSan 报 `FATAL: ThreadSanitizer: unexpected memory mapping`，你怎么证明不是自己代码或 CMake 预设写错了？

- **30 秒参考回答**：用**最小对照实验**把变量降到零。用完全相同的 GCC 13.3 和 `-fsanitize=thread` 编译一个只有 `int main() { return 0; }` 的空程序，运行同样报 `unexpected memory mapping`（退出 66）；再用进程级 `setarch x86_64 -R` 关掉单次进程的 ASLR，空程序退出 0，`dependency_probe` 5 个用例也全部退出 0。
- **深入解释**：这一步把“CMake 链接错误”、“Boost 库问题”、“探针代码 bug”逐一排除，直接锁定到宿主机内核 `7.0.0-44-generic` 的默认 ASLR 虚拟地址布局与 GCC 13.3 libtsan 的兼容性限制。同时必须说明边界：这不代表未来多线程代码已经通过了 TSan——预编译的 Boost 静态库本身未做 TSan 插桩，M02 并发开发前需要确定长期方案。
- **源码/测试证据**：[docs/testing/M00.md](../testing/M00.md)、[M00-r1.md](../review/M00-r1.md) 第 3 节。
- **下一层追问与边界**：为什么不直接修改 `/proc/sys/vm/mmap_rnd_bits`？因为那是全局内核安全参数，而且无权/不应该为了跑测试改宿主机安全设置；排查时只用进程级只读手段 `setarch x86_64 -R`。

## 4　现场手写或画图

### 题 1（画图）：画出 `dependency_probe` 的目标与依赖图

- **输入前提**：源文件有 `probe.cpp`、`mysql.cpp`、`redis.cpp`，使用独立 Boost `1.92.0` 与系统 OpenSSL `3.0.13`。
- **要求**：标注出哪些是静态链接的 Boost 库、哪些是 header-only + 单 TU 实现、哪些是动态链接的系统库，以及传递依赖走向。
- **失败判据**：把 `Boost::mysql` 或 `Boost::redis` 误画成动态库 `.so`；漏标 `boost/redis/src.hpp` 的单 TU 边界；遗漏 `OpenSSL::SSL` / `OpenSSL::Crypto`。
- **参考解答**：见 [M00.md](M00.md) 第 2 节的 Mermaid 依赖图。
- **本人答案**：待本人独立画完后另存至 `docs/learning/M00-personal.md`。

### 题 2（手写）：编写一段安全的离线 `connection_pool` + `post` 最小探针

- **输入前提**：已知头文件已包含 `utility`、`asio`、`mysql`、`memory`，要求不连接真实数据库、不拷贝 `pool_params`、回调不引用已销毁局部变量。
- **要求**：写出约 10–15 行 C++17 片段，包含 `io_context`、延迟执行计数回调、`connection_pool` 构造及至少 2 条断言。
- **失败判据**：`pool` 声明在 `io` 之前；直接传左值 `params`；lambda 按 `[&]` 引用局部对象并假设异步安全。
- **参考解答**：

```cpp
boost::asio::io_context io;
auto calls = std::make_shared<int>(0);
boost::asio::post(io, [calls] { ++*calls; });
assert(*calls == 0);
assert(io.run() == 1u && *calls == 1);

boost::mysql::pool_params params;
boost::mysql::connection_pool pool(io, std::move(params));
assert(&pool.get_executor().context() == &io);
// 退出作用域时先析构 pool，再析构 io
```

- **本人答案**：待本人独立手写后另存至 `docs/learning/M00-personal.md`。

## 5　复习安排

- **当天**：读完 [M00.md](M00.md)，合上文档用 90 秒口述“为什么 M00-C 不能改主目标”。
- **第 3 天**：遮住答案，手画一遍 `dependency_probe` 依赖图，默写 `connection_pool` 离线构造与析构顺序。
- **第 7 天**：按“问题 → 约束 → 方案 → 证据 → 限制”一次一题模拟 Q1–Q4 追问。
- **个人记录**：本人原答、疑问、纠错和后续可写入简历的真实贡献，均另存至 `docs/learning/M00-personal.md`，不改动本参考稿或审核报告原文。
