# M02 第 1 轮开发交接

分支 `feat/m02-network`，起始基线 `5fe3241aa3ec34b295f241da2c5a612014dacc78`。开工时工作区干净，HEAD、本地 `main` 与保留分支 `feat/m01-protocol` 一致，`git merge-base --is-ancestor feat/m01-protocol main` 退出 0。M01 已由本人放行并归档。r1 候选待用户提交，agy 从实际 HEAD 读取完整哈希，独立报告预期路径为 `docs/review/M02-r1.md`。

- 交付仅监听 127.0.0.1 的 TCP 节点，接入 [v1](../../contracts/protocol.md) 的 PING、PONG 和错误响应。
- ServerApp 装配线程与信号，Listener 限制接入，Session 持有每条连接，SessionDirectory 记录匿名连接的弱引用。
- 一条读链、一个在途写，投递前预留整帧字节，回调保活在途帧，关闭与摘除只执行一次。
- 不引入握手、用户身份、数据库、Redis、跨节点通知或新协议字段。无契约或持久化语义变更。
- 反例包括首字节后停发、半关闭、坏帧后跟合法帧、停写超额、关闭后迟到回调、排空中立即停止。

## 变更与入口

|路径|职责与核对位置|
|---|---|
|[CMakeLists.txt](../../CMakeLists.txt)|增加 relayim_net、relay-server、session_tests、timer_demo 和 M02 三组 CTest。协议与网络目标共用 C++17、关闭扩展和 sanitizer 设置，保留原有测试|
|[src/app/main.cpp](../../src/app/main.cpp)|参数校验、ServerApp、SIGINT/SIGTERM、线程 join 和退出计数。正常信号路径先关闭监听并请求限时排空，依靠异步操作自然结束 run。启动或运行抛异常才强制停止 io_context|
|[listener.hpp](../../src/net/listener.hpp)、[listener.cpp](../../src/net/listener.cpp)|acceptor 与重试 timer 共用监听 strand。新 socket 使用原 io_context。admit 在注册前检查连接数和最近 1 秒的接入数，超限直接释放新 socket，accept 错误延迟 100 ms 重试|
|[session_directory.hpp](../../src/net/session_directory.hpp)、[session_directory.cpp](../../src/net/session_directory.cpp)|ByteBudget 与节点计数。按单调递增连接号注册、移除，锁内取弱引用快照，锁外提升并请求排空。按 uid 分组留待有身份的模块|
|[session.hpp](../../src/net/session.hpp)、[session.cpp](../../src/net/session.cpp)|Limits、Session、Frame。读首字节、读剩余头、读正文、响应、排队、计时、停止和排空均由连接 strand 串行处理。外部 send 与 stop 在投递前使用原子预算和关闭标记|
|[timer_demo.cpp](../../tests/net/timer_demo.cpp)、[session_tests.cpp](../../tests/net/session_tests.cpp)|最小取消实验、只借用裸视图的假写端、慢读背压、预算及并发停止。替身只在测试目标装配，服务端无故障开关|
|[tcp_tests.py](../../tests/net/tcp_tests.py)、[slow_reader.py](../../tests/net/slow_reader.py)|真实节点子进程、1/2/4 线程、协议和退出断言。另有受内核缓冲影响的可选慢读实验|
|[复测手册](../testing/M02.md)、[手测入口](../testing/manual.md)、[进度](../../tracking/status.md)、本交接|可执行命令、演练证据、已集成基线和 r1 状态|

## 最小 Demo 与实现取舍

先在仓库根独立编译运行，再接入 CMake。一次运行打印 `thread=128700377589568 generation=7 cancelled=1`，退出 0。线程号可变。代次是实验捕获的常量，真实会话每次重设 timer 时递增。

```bash
mkdir -p build/m02-demo
/usr/bin/g++ -std=c++17 -pthread -I/opt/relay-deps/boost-1.92.0/include tests/net/timer_demo.cpp -o build/m02-demo/timer_demo
build/m02-demo/timer_demo
```

1. **分帧与心跳**　采用 1 + 3 字节组合读，首字节到达时把空闲时限切到整帧时限。头体之间不续期。`arm` 回调同时检查错误与代次，避免旧成功回调关闭新阶段。复用 M01 的 `decode_header` 先验长再 resize，精确读满后调用 `CommandParser::parse`。未使用持有分片的 `FrameCodec::push`，无需额外调用 `finish`。残帧不交付，接收缓冲由 self 保活到取消回调结束。组合读多一次发起，换取明确的起算点。
2. **错误与半关闭**　BAD_REQUEST 回显有效 rid 后继续，UNSUPPORTED_VERSION 回显后只排空已有响应，无有效 rid 或结构错误不回包。终止判定之后不再发起下一读。EOF 允许已入队的回复限时写完，故半关闭客户端仍可读回前序完整响应。接收超时、写错误、超额和显式 stop 直接关闭。
3. **预算与单写**　按头加正文计费。外部 send 在 post 前依次申请本连接、节点预算，CAS 用剩余额度比较避免加法溢出。第二步失败也由 Frame 析构归还第一步。成功只表示接受投递，关闭竞争下可能丢弃。同步 PING 在 strand 上直接走同一预留和入队路径。空队列变为非空时起写，之后由完成回调弹出并续写。在途帧另由完成回调捕获，清队列不会提早释放其字节和内存。预算不包含读缓冲、容器元数据或内核缓冲。
4. **退出**　监听器关闭后锁外遍历目录快照。排空只给已进入写队列的帧留时间，超时后关闭。独立原子 Gate 合并重复 stop，允许 draining 升级到 stopped。最终状态和队列只在 strand 中改动，迟到读写回调不重启操作。正常退出打印活动连接和写预算，两者非零则返回失败。

默认 `--port 9101 --threads 4`。端口 0 由内核分配，线程数 1 至 64。其余正整数选项如下。架构未定的接入速率与排空期限取实验起点，不代表容量结论。

|选项|默认值|
|---|---|
|`--session-bytes`、`--node-bytes`|262144、67108864|
|`--max-connections`、`--accept-per-sec`|512、128|
|`--idle-ms`、`--frame-ms`、`--drain-ms`|60000、10000、2000|

## 失败样本与实测

- 先写 TCP 及假写端断言。实现前 `python3 -B tests/net/tcp_tests.py build/debug/relay-server TcpTests.test_first_byte_and_body_deadline` 因服务端尚不存在退出 1。会话测试语法检查缺少 `net/session.hpp`，退出 1。这两项只说明入口缺失。
- 开发中复现了可观察的逻辑错误。执行 `build/debug/session_tests --run_test=stop_interrupts_drain --color_output=no`，先卡住首写再 drain、stop，原实现共用布尔标志，stop 被吞掉，目录仍为 1，断言 `[1 != 0]`，退出 201。改用三级 Gate 后该用例和排空截止用例均通过。受限终端按手册加 Bubblewrap 前缀。
- 本机 Ubuntu 24.04.4、G++ 13.3、Boost 1.92、CMake/CTest 4.5.2、Ninja 1.13.2。默认沙箱直接运行 session_tests 因 socket open 权限错误退出 201。以下使用独立网络回环，详见[手测命令和原始观察](../testing/M02.md)。本地日志在 `artifacts/M02/`，不随候选提交。
- 四个预设分别执行 `cmake --preset 名称`、`cmake --build --preset 名称 --parallel 1`，再执行 `ctest --preset 名称 -L M02 --no-tests=error --output-on-failure -V` 和去掉标签的全量命令。Debug、Release、ASan 各 3/3、13/13，配置、构建及测试退出均为 0。
- TSan 默认地址布局在启动阶段遇到 `unexpected memory mapping`，M02 0/3、退出 8。在隔离环境对 CTest 及子进程加 `/usr/bin/setarch x86_64 -R` 后 3/3、13/13，退出 0。额外 `--repeat until-fail:20` 运行 network_session 20 次，退出 0。真实节点与假写竞争均有四个 run 线程的用例。
- M02-A 单字节和缺尾正文各超时关闭一次，stop 后仍能读取首帧。M02-B 开发者在 9101 演练 `python3 tools/wire.py --port 9101`，两个有序 PONG、三个非法长度通过，节点和探针退出 0。M02-C 假写端打印 `producers=4 peak=1 bytes=0`。另跑 `python3 -B tests/net/slow_reader.py build/debug/relay-server`，真实慢读超限 1 次，第二个探针通过，最终 `active=0 bytes=0`，退出 0。
- 未验证长时间满载、跨机网络、系统资源耗尽或预装库内部的并发行为。原有 MySQL、Redis 未连接。独立审核、本人复测与放行均待后续完成。

**REVIEW**　等待用户检查差异并提交 r1 候选，再切换 agy。正式技术学习资料与面试资料由 agy 在最终 PASS 后整理。M03 仍为 WAIT。
