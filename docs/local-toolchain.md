# RelayIM 本机工具链

## 已确认环境

以下记录来自用户在 M00 开始前提供的 Ubuntu 终端实测结果。仓库内 C++ 探针的构建方法及本轮证据见[构建说明](toolchain.md)与 [M00 手册](testing/M00.md)。

|组件|实际版本或位置|使用约定|
|---|---|---|
|操作系统|Ubuntu 24.04.4 LTS，x86_64|在同一 SSH 主机执行|
|GCC / G++|13.3.0，/usr/bin/gcc 与 /usr/bin/g++|固定 C++17、关闭 GNU 扩展|
|独立 CMake / CTest|4.5.2，/opt/relay-deps/cmake-4.5.2/bin|本项目选用，保留原 /snap/bin/cmake|
|Ninja|1.13.2，/usr/local/bin/ninja|单任务起步以降低虚拟机编译内存压力|
|独立 Boost|1.92.0，/opt/relay-deps/boost-1.92.0|严格选用同一发行版的头文件和库|
|Boost_DIR|/opt/relay-deps/boost-1.92.0/lib/cmake/Boost-1.92.0|CMake CONFIG 精确版本，校验实际查找路径|
|系统 Boost|1.83.0，/usr/include/boost|保留，负向版本实验可使用|
|OpenSSL|3.0.13，libssl-dev|Threads、OpenSSL 通过 CMake 目标链接|
|libsodium-dev|1.0.18 Ubuntu 包|认证模块使用，M00 不做业务认证|
|Bubblewrap|0.9.0，/usr/bin/bwrap|此前无网络沙箱探针成功，可继续隔离构建|
|Git|2.43.0|仅写当前仓库|
|Codex CLI / agy CLI|0.180.0 / 1.5.16（此前检查）|登录与代理沿用现有配置，当前使用桌面端交接|

此前在独立目录完成真实 C++17 编译、链接与 CTest，结果为 7/7 tests passed、BOOST_VERIFY=PASS，覆盖 Asio、JSON、Charconv、MySQL、Redis、Beast、Boost.Test。MySQL 池和 Redis 对象检查均离线执行，数据库连接、事务、跨节点通信仍待对应模块实际测试。软件来源与归档摘要只填写已核实内容，不虚构。

## 只在项目命令中选择工具

在 Ubuntu 工程根目录执行，只读检查：

```bash
/usr/bin/g++ --version
/opt/relay-deps/cmake-4.5.2/bin/cmake --version
/opt/relay-deps/cmake-4.5.2/bin/ctest --version
/usr/local/bin/ninja --version
grep -E '^#define BOOST_(VERSION|LIB_VERSION) ' /opt/relay-deps/boost-1.92.0/include/boost/version.hpp
```

M00 生成预设后使用如下命令，临时 PATH 仅作用于括号内的子 Shell，不改变代理变量或终端配置：

```bash
(
    set -e
    export PATH="/opt/relay-deps/cmake-4.5.2/bin:$PATH"
    cmake --preset debug
    cmake --build --preset debug --parallel 1
    ctest --preset debug --no-tests=error --output-on-failure -V
)
```

也可直接以独立 cmake/ctest 的绝对路径执行相同参数。构建产物放本项目 build/。审核者使用单独的已忽略构建目录，例 build/review/r1，先核对候选预设再设置实际目录，避免复用开发者的对象文件。首次实际编译若被已有沙箱阻止，报告具体命令和错误，不放开全局权限。

## M00 构建约束

- CMakePresets.json 提供 debug、release、asan、tsan 同名配置、构建、测试三套入口，Ninja、G++，独立 build 子目录。ASan 可组合 UBSan，TSan 独立构建。实际未跑的 sanitizer 标为待验证。Debug 首先单任务构建。
- 使用 CMake target 管理包含目录、编译标准、链接和传递依赖。默认指定独立前缀，find_package(Boost 1.92.0 EXACT CONFIG REQUIRED COMPONENTS asio json charconv mysql redis beast unit_test_framework PATHS "/opt/relay-deps/boost-1.92.0" NO_DEFAULT_PATH)，再验证实际 Boost_DIR 和 BOOST_VERSION == 109200。留项目级缓存变量用于明确选择负向测试前缀，负向测试使用全新构建目录，禁止自动回退系统版本或联网下载。
- Asio 链接 Threads::Threads。MySQL 使用 Boost::mysql、Boost::charconv、OpenSSL::SSL、OpenSSL::Crypto。构造 pool 时显式 #include <utility> 并用 std::move(params)，ssl_ctx 中的 ssl::context 不可拷贝。Redis 使用 Boost::redis，使用 boost/redis/src.hpp 的实现方式时全目标只允许一个翻译单元包含它。链接 JSON、Charconv、Test 等需要的实际目标。以此前成功探针或本机同版本头文件和 CMake 目标为准。
- 验证 post 回调执行、JSON 往返、charconv 转换、构造并析构 MySQL 池、Redis 连接和请求、Beast HTTP 基本对象、Boost.Test。在 M00 内不联网、不启数据库。可以用多个翻译单元减少模板编译压力。
- CTest 真实用例标记 M00，提供至少一个真实 dependency_probe 测试。再运行所有既有测试。错误版本实验使用临时构建目录显式指向旧前缀，必须检查版本不匹配或缺失的独立配置原因。缺库实验在隔离小目标中移除实际被调用的链接目标，观察链接失败原因，然后恢复并重新编译，禁止损坏主构建。脚本和实测输出纳入交付证据。
- 未来数据库、Redis 及故障注入使用项目专用测试环境；不能因本机安装了这些服务便使用原数据库。依赖服务的版本和隔离方案由对应模块确定。
