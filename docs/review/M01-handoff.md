# M01 第 1 轮开发交接

- 分支 `feat/m01-protocol`，起始基线 `f34fcf13084fc36b3c5f975d7c60636cf360c17d`。开工时工作区干净，HEAD 与 `main`、`origin/main` 一致，M00 保留分支已集成至 `main`。
- 轮次 r1。候选待用户提交，agy 审核时读取真实 HEAD。
- 交付行为是 4 字节大端帧编解码、任意片段输入与 PING 校验。
- `FrameCodec` 按单个输入流维护头体状态，`CommandParser` 对完整正文返回拥有数据的命令或错误。
- 先验证长度，再写入正文缓冲。收齐才交付，EOF 丢弃残帧，非法头终止该流。
- 范围限纯编解码与测试。TCP、异步 I/O、超时计时、实际发回 PONG 或 ERROR、数据库与新增命令留待后续模块。
- 失败用例覆盖 0/65537、最大合法长度、半帧、错误头之后的字节、深度 17、非法 UTF-8、重复键和无效请求标识。

## 入口与变更

|文件|职责|
|---|---|
|[frame_codec.hpp](../../src/protocol/frame_codec.hpp)、[frame_codec.cpp](../../src/protocol/frame_codec.cpp)|`encode_header`、`decode_header`、`encode` 提供同一套长度校验。 `push` 按输入视图消费字节，一次最多交付一帧。 `finish` 用于 EOF 或外层超时|
|[command_parser.hpp](../../src/protocol/command_parser.hpp)、[command_parser.cpp](../../src/protocol/command_parser.cpp)|`UniqueKeys` 通过 Boost.JSON 事件检查重复键，`parse_envelope` 校验 v、type 和 rid。错误携带关闭判定及可回显的有效 rid|
|[protocol_tests.cpp](../../tests/protocol/protocol_tests.cpp)、[CMakeLists.txt](../../CMakeLists.txt)|帧、命令和 Demo 三组 CTest 入口，统一标记 M01。 `relayim_protocol` 静态库私有链接 Boost.JSON，探针与既有回归沿用原入口|
|[协议契约](../../contracts/protocol.md)、[本人复测手册](../testing/M01.md)、[测试总入口](../testing/manual.md)、[进度](../../tracking/status.md)|记录 M01 对 v1 的错误判定、可执行复测、已集成基线及交接状态|

## 关键取舍和最小 Demo

```bash
build/debug/protocol_tests --run_test=demo/manual_fragments --color_output=no
```

输出 `bytewise=2 combined_before_tail=2 combined_after_tail=3`。Demo 每次将输入片段包装为 `std::string_view`，循环调用 `push` 直到片段用尽。第一帧结果归调用方所有，剩余片段仍可继续使用。下一模块可以复用独立的头部 API 做组合读，也可以复用 `push` 接收读到的片段，二者使用同一大端长度规则。本模块用可喂片段的测试适配器验证这条规则。

- 长度逐字节移位，不依赖主机字节序、对齐或 C 字符串结束符。正文只追加已收到且属于当前帧的字节，非法长度报错时不会按声明长度分配。发生终止错误后保留错误状态，调用方可据此结束该流。
- 事件检查对每个对象维护有序键集合，比较 JSON 转义解码后的字节。帧上限约束总输入，深度限 16，事件处理还限制成员数、数组元素数与键值字节数。先完成事件检查，再用 Boost.JSON DOM 验证完整正文和命令信封。多一次扫描换来复用成熟的语法、Unicode 和 DOM 实现，避免 DOM 合并重复键后无法识别。两个阶段的临时内存分开释放。
- 有效 PING 的 `rid` 复制为自有字符串。字段错误且 rid 有效时可返回 BAD_REQUEST 并继续；可识别的未知整数版本携带 rid 并要求关闭；结构错误或 rid 无效时直接关闭。测试组合了可继续错误、有效 PING、重复键错误及随后的字节，断言只有有效 PING 被上层接受。
- 合法 v1 PING 的线格式不变。契约补充了错误判定的优先级。真实网络层需要按关闭判定停止处理同一输入中的后续帧，并用自己的资源和时限策略管理解码器。

## 实测与限制

- 先以空实现运行三组断言，CTest 退出 8、0/3。典型失败为长度编码无结果、解码未消费输入以及有效 PING 未被识别。实现后重新构建、先运行 M01 标签再跑全量。
- Debug 配置、构建和 M01 3/3，退出均为 0。默认沙箱全量 8/10、退出 8，两个既有 Python 回归在本地 socketpair 处报权限错误。Bubblewrap 无网络复跑 10/10、退出 0，命令见[手册](../testing/M01.md)。
- Release 配置、构建和 M01 3/3 均退出 0。ASan 默认沙箱的泄漏检查受限，Bubblewrap 无网络全量 10/10、退出 0。
- TSan 配置和构建均退出 0。默认运行的帧组遇到 M00 已知的地址映射限制，M01 2/3、退出 8。Bubblewrap 内使用进程级 `setarch x86_64 -R` 按手册复跑 3/3、退出 0。默认环境的限制保留，测试只覆盖单线程协议逻辑。
- 日志在本地忽略目录 `artifacts/M01/`，可用手册命令复跑。模块不启动真实 TCP 服务，未测网络读写和多线程会话。

状态为 REVIEW。候选和独立审核由用户提交、切换 agy 后确定。正式技术学习资料由 agy 在 PASS 后整理。
