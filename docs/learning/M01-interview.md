# M01 面试复习资料（审核后）

- **模块**：M01（帧协议与纯编解码）
- **最终 PASS 候选完整哈希**：`9abb886130e47257eab695a9e718894089839665`（分支 `feat/m01-protocol`）
- **审核报告**：[M01-r1.md](../review/M01-r1.md)（裁决：`PASS`，0 项确认缺陷）
- **实测范围与限制**：仅涵盖单线程离线内存编解码、分片/粘包、EOF 残帧、`PING` 命令校验、分配拦截与 ASan+UBSan 反例。不包含真实 TCP 网络读写、多线程并发、定时器或压测 QPS；下列讲述稿为**参考材料**，个人实际经历与简历表述须本人复测确认后使用。

## 1　一页速记

- **解决的问题**：TCP 是有序字节流而非消息队列，必须自己建立消息边界、防御恶意大长度预分配，并在进入业务层前拦掉非法 UTF-8、超深嵌套、转义等价重复键和伪造身份字段。
- **真实设计**：4 字节无符号大端长度头 + `[1, 65536]` 字节正文；`FrameCodec` 禁拷贝、增量追加正文、收齐后 `std::exchange` 交付所有权、`finish()` 丢弃残帧并 `swap` 释放缓冲；`CommandParser` 无状态，先跑 `boost::json::basic_parser<UniqueKeys>`（深度 16、禁非法 UTF-8/UTF-16、逐对象拦截转义解码后的重复键），释放临时集合后再跑 `boost::json::parse` 校验整段与 `PING` 信封白名单。
- **关键 API**：`FrameCodec::{encode_header, decode_header, encode, push, finish}`、`CommandParser::parse`、`CommandError::close_connection`、`UniqueKeys::{on_key_part, on_key}`、`valid_rid`。
- **常见坑**：用 `strlen` 或 `reinterpret_cast<uint32_t*>` 解帧头；带符号 `char` 左移符号扩展；收到合法 `65536` 头就先 `reserve(65536)` 被慢连接打爆内存；信任 Boost.JSON DOM 默认行为导致重复键被静默覆盖；收到终止错误后继续消费同缓冲区粘包的下一帧。
- **证据边界**：`debug` / `release` / `asan` 均为 M01 3/3、全量 10/10 退出 0；`bwrap --unshare-net` 10/10 退出 0；`tsan` 默认 ASLR 受限，进程级 `setarch x86_64 -R` 下 3/3 退出 0；独立反例 CE1–CE9 全部通过（含 `operator new` 拦截 0 分配实证与 65536B 最坏耗时 4ms/2ms）。

### 30 秒项目讲述（参考稿，个人经历待确认）

> RelayIM 的 M01 负责纯 C++17 的帧协议与命令解析。我们用“4 字节无符号大端长度 + 1 到 65536 字节 JSON 正文”解决 TCP 粘包/半包，非法长度在分配正文前直接拒绝，合法大帧也按实际到达字节增量追加以防慢连接内存放大。命令层因为 Boost.JSON DOM 会静默覆盖重复键，所以我先用 `basic_parser` 事件处理器按对象校验转义解码后的重复键、深度 16 和严格 UTF-8/UTF-16，释放临时键集合后再构建 DOM 校验 `PING` 白名单与错误关闭判定。

### 90 秒项目讲述（参考稿，个人经历待确认）

> 在接 Boost.Asio 真实网络之前，我先把协议边界做成零 I/O 依赖的 `relayim_protocol` 静态库。帧层 `FrameCodec` 用逐字节移位实现大端编解码，规避未对齐访问、严格别名和带符号 `char` 符号扩展问题；`push(string_view&)` 一次最多交付一帧，收齐后通过 `std::exchange(body_, {})` 转移所有权并重置状态，既能应对任意分片和粘包，又不会给上层留下悬空视图。对于恶意长度 `0` 或 `65537`，收满 4 字节立刻置 `invalid_length` 返回；哪怕遇到合法的 `65536` 长度头，也不提前 `reserve(65536)`，而是收到多少追加多少，EOF 或超时调 `finish()` 时统一判为 `truncated_frame` 并 `swap` 释放缓冲。命令层 `CommandParser` 采用两遍校验：第一遍自定义 `UniqueKeys` 事件处理器，通过 `on_key_part` 和 `on_key` 收集经 JSON 解码后的键，拦截像 `"rid"` 和 `"ri\u0064"`、甚至代理对和原始 Emoji 这样的等价重复键，同时开启严格 UTF-8/UTF-16 和深度 16 上限；第二遍再调 `json::parse` 拒绝尾部多余数据并按 `rid` → `v` → `type`/白名单顺序分级报错，区分可继续的 `BAD_REQUEST` 和必须断链的终止错误。审核时我们还用全局 `operator new` 拦截实证了慢连接/非法长度 0 分配，并穷举了 10 字节全部 512 种分片和 20KB 长键重复反例。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|TCP 字节流与粘包/半包|TCP 仅保证字节有序无丢失，不保留应用层 `send` 调用边界；接收端缓冲切分受 MSS、Nagle、滑动窗口与调度影响|[frame_codec.cpp](../../src/protocol/frame_codec.cpp#L44-L80)、[protocol_tests.cpp](../../tests/protocol/protocol_tests.cpp#L119-L140)|假设“一次 `read` 必得一帧”导致解析崩溃、错序或丢失粘包后半帧|
|网络字节序与未对齐/严格别名 UB|网络协议通常固定大端（高字节在前）；把 `uint8_t*` 强转为 `uint32_t*` 可能触发未对齐访问或 strict aliasing UB|[frame_codec.cpp](../../src/protocol/frame_codec.cpp#L8-L29)|直接强转并在小端 x86 上忘转字节序，或在 `-O2/-O3` 下触发未定义行为|
|显式长度 vs `strlen` / 字符数 vs 字节数|二进制或含 `\0` 的载荷不能靠 `strlen` 定长；UTF-8 一个字符可占 1–4 字节，线长必须按编码后**字节数**计算|[frame_codec.hpp](../../src/protocol/frame_codec.hpp#L17)、[protocol_tests.cpp](../../tests/protocol/protocol_tests.cpp#L63-L73)|用 `strlen` 遇 `\0` 截断；按字符数算头长导致中文 `中𐍈`（2 字符=7 字节）帧边界错位|
|缓冲所有权、增量分配与 `swap` 释放|`std::string::clear()` 通常保留堆容量；`std::exchange` 可原子转移所有权并复位；`string{}.swap(s)` 强制归还内存|[frame_codec.cpp](../../src/protocol/frame_codec.cpp#L77-L91)|按声明头长预分配 64 KiB 遭慢连接内存放大攻击；EOF 后残留大缓冲长期占用内存|
|JSON 重复键与 DOM 覆盖陷阱|RFC 8259 未强制对象键唯一，多数 DOM 解析器遇重键默认后值覆盖前值或保留首个，可能被用于安全绕过|[command_parser.cpp](../../src/protocol/command_parser.cpp#L21-L58)|仅靠 DOM 解析，`"rid":"ok","ri\u0064":"evil"` 被静默合并而绕过检查|
|错误分级与连接关闭判定|协议/帧/结构/版本/无效 `rid` 错误意味流同步或契约已破，须关闭；字段可定位且流未损坏的 `BAD_REQUEST` 可回错继续|[command_parser.hpp](../../src/protocol/command_parser.hpp#L23-L28)、[protocol.md](../../contracts/protocol.md)|结构错误后不关闭连接，或遇到 `duplicate_key`/`unsupported_version` 仍继续处理同缓冲区粘包帧|

## 3　面试官常见提问及追问

### Q1（基础）：为什么两次 `send` 不一定对应两次 `read`？为什么不能用 `strlen` 决定二进制帧长度？

- **30 秒参考回答**：TCP 是面向字节流而不是面向报文的协议，内核可以合并两次 `send`（粘包），也可以把一次 `send` 拆成多段投递（半包），应用层必须自己定义长度前缀或分隔符。`strlen` 遇到第一个 `\x00` 字节就会停止，而且没有长度上限保护，一旦输入不含 `\0` 会越界读引发崩溃。
- **深入解释**：本项目使用固定 4 字节无符号大端长度头（范围 `1..65536`）紧随正文。在 `exhaustive_short_stream_partitions` 用例里，两帧正文故意包含 `'A'` 和 `'\0'` 共 10 字节，穷举了全部 512 种分割方式，结果均完整交付两帧且顺序不变。
- **源码/测试证据**：[frame_codec.cpp](../../src/protocol/frame_codec.cpp#L44-L80)、[protocol_tests.cpp](../../tests/protocol/protocol_tests.cpp#L119-L140)。
- **下一层追问与边界**：为什么不改用 `\n` 行分隔协议？行分隔要求正文内不能出现裸换行（必须转义）且无法零开销承载二进制载荷，而且在收到 `\n` 之前必须扫描整段输入；固定长度头收齐 4 字节就能在分配前直接拒掉超长帧。

### Q2（基础）：为什么 `decode_header` 逐字节移位，而不是把 4 字节强转成 `uint32_t*` 再调 `ntohl`？顺便解释中文字符数和 UTF-8 字节数的区别。

- **30 秒参考回答**：逐字节移位完全规避了三个问题：一是未对齐指针解引用风险，二是 C++ 严格别名（strict aliasing）违例，三是主机大小端假设；在 `-O3` 下现代编译器还能将其优化成一条大端读取/字节交换指令。UTF-8 是变长编码，帧头存的是编码后的**字节数**而不是字符数。
- **深入解释**：在 `decode_header` 中 `header` 是 `std::array<std::uint8_t, 4>`，每字节先作为无符号值参与 `(size << 8) | byte`，不会发生 x86_64 下带符号 `char` 的负值符号扩展。中文字符数 vs 字节数的实测例子是 `u8"中𐍈"`：只有 2 个 Unicode 字符，但 `中` 占 3 字节、`𐍈`（U+10348，辅助平面）占 4 字节，总计 **7 字节**，编码后帧头必须是 `00 00 00 07`。
- **源码/测试证据**：[frame_codec.cpp](../../src/protocol/frame_codec.cpp#L19-L29)、[protocol_tests.cpp](../../tests/protocol/protocol_tests.cpp#L63-L73)。
- **下一层追问与边界**：`encode_header(std::size_t size)` 在 64 位机器上如果收到 `1ULL << 32`，会不会因为截断到 32 位变成 `0`？不会，因为代码先判断 `if (size == 0 || size > max_body_size) return std::nullopt;`（审核 CE2 已验证）。

### Q3（基础）：为什么 `FrameCodec::push` 传入 `std::string_view&`，返回值却是 `std::variant<NeedMore, std::string, FrameError>`？

- **30 秒参考回答**：传 `std::string_view&` 是为了**零拷贝推进消费游标**——每次最多交付一帧，同片段里剩下的字节留在 `input` 中供下一次循环继续处理，发生 `invalid_length` 时尾字节也不会被误吞。返回 `std::variant` 则是把“需要更多数据 / 交付一帧拥有所有权的正文 / 终止错误”做成封闭类型，让调用方不可能漏处理状态，也不用依赖出参约定或异常控制流。
- **深入解释**：相比返回 `std::string_view`，返回 `std::string` 并配合 `std::exchange(body_, {})` 可以确保交付后的帧归调用方独占，下一帧覆写内部缓冲或 `FrameCodec` 析构时绝不会产生悬空视图；而 `valid_rid` 拷贝进 `Ping::rid` 同理保证了跨帧/跨线程生命周期安全。
- **源码/测试证据**：[frame_codec.hpp](../../src/protocol/frame_codec.hpp#L13-L37)、[protocol_tests.cpp](../../tests/protocol/protocol_tests.cpp#L214-L225)。
- **下一层追问与边界**：如果 `push()` 返回 `NeedMore`，能保证 `input` 已经被完全消费吗？可以——因为 `header_used_ < 4` 时循环必走到 `input.empty()`，`body_.size() != expected_` 时 `std::min` 必取 `input.size()`。

### Q4（项目追问）：收到 `00 01 00 01`（65537）或合法头 `00 01 00 00`（65536）但只发 10 字节就断链，解码器会不会先分配 64 KiB 内存？怎么证明？

- **30 秒参考回答**：**都不会分配 64 KiB**。非法长度 `65537` 在收齐第 4 字节调 `decode_header` 时立刻返回 `invalid_length`；合法长度 `65536` 也只记录 `expected_ = 65536`，不调 `reserve(expected_)`，正文按实际到达的字节增量 `append`，10 字节甚至直接落在 `std::string` 的 SSO 栈内缓冲里，堆分配次数是 **0**。
- **深入解释**：审核阶段我们专门写了反例 CE1，重载全局 `operator new` / `operator delete` 计数并追踪存活分配数：
  - 整段与逐字节输入 `0`、`65537`、`0x7fffffff`、`0xffffffff` → `g_alloc_count == 0`、`g_alloc_bytes == 0`，且尾字节 `"TRAILING_PAYLOAD"` 保持未消费。
  - 合法头 `65536` 后接 0 字节或 10 字节并直接 `finish()` → `g_alloc_count == 0`，返回 `truncated_frame`。
  - 合法头 `65536` 后接 1024 字节（超过 SSO）→ 总分配 `< 8192` 字节，调用 `finish()` 后内部执行 `std::string{}.swap(body_)`，存活分配数立刻归 `0`。
- **源码/测试证据**：[frame_codec.cpp](../../src/protocol/frame_codec.cpp#L59-L92)、[M01-r1.md](../review/M01-r1.md)（CE1）。
- **下一层追问与边界**：这是否意味着完全防住了慢连接？内存放大防住了，但攻击者仍可以占着 socket 连接慢慢发字节——真正的慢连接防御还必须配合 M02 的首字节超时计时器（10 秒收齐一帧）、连接数上限和超时后调用 `finish()` 关闭连接。

### Q5（项目追问）：Boost.JSON 的 DOM 默认怎么处理重复键？为什么先跑 `basic_parser<UniqueKeys>` 再跑 `json::parse`，遇到超过 4096B 的长键或代理对转义怎么保证不漏判？

- **30 秒参考回答**：Boost.JSON 构建 DOM `object` 时默认会合并同名键，仅靠 DOM 根本无法察觉重复键。所以我用两遍方案：第一遍用 `basic_parser<UniqueKeys>` 订阅 SAX 事件，在每个对象作用域维护 `std::set<std::string>`，等该层结束 `pop_back()`；第二遍确认整段无多余数据后才构建 DOM。
- **深入解释**：之所以能防住长键和转义绕过，靠两点：
  1. `basic_parser` 在向 handler 派发 `on_key_part` / `on_key` 之前，已经把 `\uXXXX` 和 UTF-16 代理对解码成标准 UTF-8 字节，并且拒绝非法 UTF-8/UTF-16（默认 `allow_invalid_utf8 = false`、`allow_invalid_utf16 = false`）。
  2. `UniqueKeys` 在 `on_key_part` 中不断向 `key_` 追加分片，直到 `on_key` 才用 `std::exchange(key_, {})` 整体插入当前对象的 `std::set<std::string>`。审核 CE4 实测了 **20,000 字节长键**（多次触发 `on_key_part`）、跨 4096 边界的 `\u0041` 转义、`\uD83D\uDE00` vs 原始 UTF-8 `😀` 以及含 `\u0000` 键名，全部准确判定为 `duplicate_key`。
- **源码/测试证据**：[command_parser.cpp](../../src/protocol/command_parser.cpp#L21-L58)、[M01-r1.md](../review/M01-r1.md)（CE4、CE8）。
- **下一层追问与边界**：为什么把 Pass 1 放在独立花括号块里？为了让 `UniqueKeys` 的临时 `std::vector<std::set<std::string>>` 在进入 Pass 2 分配 DOM 之前先析构，避免双份内存峰值叠加。两遍扫描在 65536B 最坏 6664 键下 Debug 仅耗时 4ms。

### Q6（项目追问）：为什么 `invalid_rid`、`duplicate_key`、`unsupported_version` 都要关闭连接，而 `bad_request` 可以继续？同一次 TCP 读缓冲里粘着下一帧时有什么坑？

- **30 秒参考回答**：`invalid_json`、`invalid_root`、`duplicate_key` 说明对方发来的根本不是合法协议帧或疑似走私/攻击；`invalid_rid` 连安全回显目标都没有；`unsupported_version` 说明协议版本不兼容，带有效 `rid` 回完错误后继续会话没有意义——这些都必须断开。只有 `rid` 合法、结构干净、版本为 `1` 但字段校验失败（如未知命令、多出 `uid`/`sender_id`）的 `bad_request`，可以回 `ERROR` 后继续复用连接。
- **深入解释**：最容易踩的坑是**粘包残留**。同一次 `async_read_some` 读回的缓冲里可能同时躺着 `[BAD_FRAME][GOOD_PING]`。`FrameCodec::push` 一次只交付一帧，不会替上层丢弃后面的字节。如果 M02 读循环在 `CommandError::close_connection() == true` 时忘了 `break` 并停止继续读取，就会把已经被污染的流里的 `GOOD_PING` 当成合法命令执行。
- **源码/测试证据**：[command_parser.hpp](../../src/protocol/command_parser.hpp#L27)、[protocol_tests.cpp](../../tests/protocol/protocol_tests.cpp#L288-L318)、[M01-r1.md](../review/M01-r1.md)（R2）。
- **下一层追问与边界**：`{"rid":"r","v":2,"type":"NOPE"}` 这种“版本错且命令也错”的情况返回什么？按契约和 `parse_envelope` 顺序，只要 `rid` 有效且 `v` 是可表示的 64 位整数（有符号或无符号）但不等于 `1`，优先返回 `unsupported_version`（带 `rid` 且关闭）。

## 4　现场手写或画图

### 题 1（手写）：手写大端 4 字节安全解码与 `push` 核心分帧逻辑

- **输入前提**：帧头 4 字节无符号大端，合法正文长度 `1..65536`，成员已有 `header_`、`header_used_`、`expected_`、`body_`、`error_`、`finished_`。
- **要求**：写出 `decode_header` 与 `push(std::string_view& input)` 的关键实现（约 30 行），必须覆盖：未对齐/无符号安全、非法长度不分配且不消费尾字节、任意分片/粘包推进游标、收齐交付后复位。
- **失败判据**：使用 `reinterpret_cast<uint32_t*>` 或 `strlen`；收到合法 `65536` 头即 `reserve(65536)`；忘记重置 `header_used_` 或 `expected_`；交付视图悬空。
- **参考解答**：见 [frame_codec.cpp](../../src/protocol/frame_codec.cpp#L19-L80) 与 [M01.md](M01.md) 第 4 节“关键代码 1”。
- **本人答案**：待本人独立手写后另存至 `docs/learning/M01-personal.md`。

### 题 2（画图）：画出 `FrameCodec` 状态机与 `CommandParser::parse` 错误关闭判定流程图

- **输入前提**：覆盖 `ReadingHeader`、`ReadingBody`、`InvalidLength`、`Truncated`、`ClosedClean` 5 种状态，以及 `CommandParser::parse` 两遍校验与 6 种 `CommandErrorCode`。
- **要求**：明确标出 `finish()` 的条件分支、Pass 1 与 Pass 2 的内存作用域边界、以及 6 种错误中哪些关闭连接、哪些携带 `rid`。
- **失败判据**：把 `0` 字节正文（仅收齐 4 字节头）画成合法结束；漏画 `duplicate_key` 的对象级作用域；混淆 `unsupported_version`（关闭+有 `rid`）与 `bad_request`（不关闭+有 `rid`）。
- **参考解答**：见 [M01.md](M01.md) 第 3.1 与 3.2 节的 Mermaid 图。
- **本人答案**：待本人独立画完后另存至 `docs/learning/M01-personal.md`。

## 5　复习安排

- **当天**：读完 [M01.md](M01.md)，合上文档用 90 秒口述“两遍 JSON 解析如何拦住转义重复键与慢连接预分配”。
- **第 3 天**：遮住答案，手写 `decode_header` + `push` 分帧循环，并重画 `FrameCodec` 状态机与错误判定图。
- **第 7 天**：按“问题 → 约束 → 方案 → 证据 → 限制”一次一题模拟 Q1–Q6 追问。
- **个人记录**：本人原答、疑问、纠错和后续可写入简历的真实贡献，均另存至 `docs/learning/M01-personal.md`，不改动本参考稿或审核报告原文。
