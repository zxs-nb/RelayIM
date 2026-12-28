# M00 离线构建说明

运行步骤及本轮结果见 [M00 测试手册](testing/M00.md)。范围是本机 C++17 依赖验证，程序入口为 Boost.Test 的 `dependency_probe`。全程使用已安装文件，无下载、安装或服务启动步骤。

## 来源与复核

复用[本机工具链记录](local-toolchain.md)中的 Ubuntu 24.04.4 LTS x86_64 安装。根目录为 `/home/zxs/桌面/RelayIM`。以下命令只读。

```bash
/usr/bin/g++ --version
/opt/relay-deps/cmake-4.5.2/bin/cmake --version
/opt/relay-deps/cmake-4.5.2/bin/ctest --version
/usr/local/bin/ninja --version
grep -E '^#define BOOST_(VERSION|LIB_VERSION) ' /opt/relay-deps/boost-1.92.0/include/boost/version.hpp
sha256sum /opt/relay-deps/boost-1.92.0/{include/boost/version.hpp,lib/cmake/Boost-1.92.0/BoostConfig.cmake}
```

|项目|实测及用途|
|---|---|
|G++ 13.3.0、Ninja 1.13.2|预设固定绝对路径，每次只编译一个源文件，避免同时展开 MySQL 和 Redis 模板|
|CMake / CTest 4.5.2|从上面的独立 bin 目录运行。预设选择编译器和 Ninja，启动 CMake 本身仍需选对路径|
|Boost 1.92.0|`/opt/relay-deps/boost-1.92.0`，头文件宏为 `109200` 和 `"1_92"`|
|系统 Boost 1.83.0|仅作 M00-A 反例，要求 `/usr/lib/x86_64-linux-gnu/cmake/Boost-1.83.0/BoostConfig.cmake` 可读|
|Threads、OpenSSL 3.0.13|系统开发环境，CMake 探测 pthread、SSL 和 Crypto|
|Python 3.12.3|标准库驱动负向实验和原有离线回归|

本机已安装文件的 SHA-256 如下，顺序同上。原始发行包、下载地址和上游签名未在本轮核验。下面两项仅供比对本机文件变化，无法证明整个发行包的来源。

```text
cf992d9d2c4f2294b69d8819e334927644a48b978bfea3c525e3f9c6dbc7cb9f  include/boost/version.hpp
fe8b0aacd59e5e51688a57f31d76a97ccd61d9aa40154eb4923152936b3a0064  lib/cmake/Boost-1.92.0/BoostConfig.cmake
```

## 构建约束

- [根工程](../CMakeLists.txt)以 `RELAYIM_BOOST_PREFIX` 为唯一搜索前缀，用 `1.92.0 EXACT CONFIG REQUIRED` 和 `NO_DEFAULT_PATH` 查找七个组件。BoostConfig 内部还会查子包，故对 Boost_DIR、版本头、导入组件的缓存目录及带配置的库路径解析真实路径，拒绝越出前缀。编译期另用 `static_assert` 检查实际包含的版本宏。
- `dependency_probe` 私有链接 `Boost::asio`、`Boost::json`、`Boost::charconv`、`Boost::mysql`、`relayim_redis`、`Boost::beast`、`Boost::unit_test_framework` 以及 `Threads::Threads`、`OpenSSL::SSL`、`OpenSSL::Crypto`。本机 JSON、Charconv、单测框架使用预编译静态库。M07 起由探针和节点共享静态目标 `relayim_redis`，它传递 `Boost::redis`，实现只在 [redis_impl.cpp](../src/notify/redis_impl.cpp) 包含一次 `boost/redis/src.hpp`。没有手工拼接全局头文件目录或库搜索目录。
- [四组预设](../CMakePresets.json)的配置、构建和测试同名，分别写 `build/debug`、`build/release`、`build/asan`、`build/tsan`。目标强制 C++17 并关闭扩展。Debug 使用 `-g1` 限制模板调试信息体积，局部变量调试信息较少。Release 保留 Boost.Test 断言。后两组在 Debug 上分别给探针编译和链接加 `-fsanitize=address` 或 `-fsanitize=thread`，保留帧指针。预装静态库、Python 及漏链小工程未重新插桩。

## 缓存与重建

在根目录核对成功配置后的缓存、编译和链接行。应看到独立 Boost 目录、`-std=c++17`、来自同一前缀的 Boost 库及系统 OpenSSL。Threads 的检测可能已在 libc 中满足。

```bash
grep -E '^(Boost_DIR|boost_(json|headers)_DIR|RELAYIM_BOOST_PREFIX|CMAKE_CXX_COMPILER|CMAKE_MAKE_PROGRAM):' build/debug/CMakeCache.txt
grep -F -- '-std=c++17' build/debug/compile_commands.json
/usr/local/bin/ninja -C build/debug -t commands dependency_probe | tail -1
```

已有缓存会保留之前的编译器和包路径。确认是自己的开发目录后，可用 `cmake --fresh --preset debug` 重置该目录的 CMake 缓存与配置，再用 `cmake --build --preset debug --clean-first --parallel 1` 强制重编。需要保留现场时直接使用新目录，例如以下一次性验证，后续两步都跟随新目录。

```bash
(
  set -e
  export PATH="/opt/relay-deps/cmake-4.5.2/bin:$PATH"
  mkdir -p build
  dir=$(mktemp -d build/m00-check.XXXXXX)
  cmake --preset debug -B "$dir"
  cmake --build "$dir" --parallel 1
  ctest --test-dir "$dir" -L M00 --no-tests=error --output-on-failure -V
)
```

M00-A 与 M00-C 每次各自创建临时目录，不修改上述缓存。缺依赖时保留报错、核对前缀，不切换系统包或自动安装。CI 仅建议在具备同一工具链和旧版对照包的隔离环境中先执行标签测试，再跑全量，单独记录两种 sanitizer 的运行结果。本轮没有添加 CI 配置。
