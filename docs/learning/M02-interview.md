# M02 面试复习资料（审核后）

- **模块**：M02（Asio 长连接与背压）
- **最终 PASS 候选完整哈希**：`d20d0e3fe7fe9c235a911e7553ce81259417c6f1`（分支 `feat/m02-network`，基线 `5fe3241aa3ec34b295f241da2c5a612014dacc78`）
- **审核报告**：[M02-r1.md](../review/M02-r1.md)（裁决：`PASS`，0 项确认缺陷）
- **实测范围与限制**：覆盖本机 IPv4 回环真实 TCP、1/2/4 线程 `io_context`、假写端背压与真实慢读实验、ASan+UBSan 及 `setarch x86_64 -R` 下的 4 线程 TSan 验证；不包含认证、数据库、Redis、跨机网络及容量/QPS 压测。下列讲述稿为**参考材料**，个人实际经历与简历表述须本人复测确认后使用。

## 1　一页速记

- **解决的问题**：在多线程 Boost.Asio 下管理 TCP 长连接，做到回调串行、单在途写、缓冲不悬空、慢读不 OOM、定时器不误杀、信号停机能排空并清零字节预算。
- **真实设计**：单 `io_context` 多线程 + 每会话独立 `strand_`；`Listener` 用 `async_accept(io_, ...)` 隔离执行器，100ms 错误退避，1s 滑动窗口限速；`SessionDirectory` 存 `weak_ptr` 并锁内快照、锁外 `drain()`；`Session` 用 1+3 字节组合读区分空闲/整帧超时并用 `generation_` 防旧回调；`send()` 在 `asio::post` 前以无溢出 CAS 预留局部+节点双层预算，由 `Frame` RAII 归还；三级原子 `Gate` 允许 `stop()` 打断 `drain()`。
- **关键 API**：`ByteBudget::{reserve, release}`、`SessionDirectory::{add, remove, snapshot}`、`Listener::{start, accept_next, admit, stop}`、`Session::{start, send, arm, read_first, read_rest, respond, write_next, written, begin_drain, close}`、`ServerApp::run`。
- **常见坑**：以为有 `strand` 就不需要写队列；在 `enqueue()` 而不是 `post()` 前预留字节；`close()` 清队列时把仍在途的帧一起释放；只检查定时器的 `if (ec)` 忽略已就绪的成功回调；收到 `SIGINT` 直接调 `io_context::stop()`；用单个布尔标志合并 `drain` 与 `stop`。
- **证据边界**：`debug`/`release`/`asan` 均 M02 3/3、全量 13/13 退出 0；默认 TSan ASLR 报地址映射失败（退出 8，0 data race），`setarch x86_64 -R` 下 M02 3/3、全量 13/13、`network_session` 20/20、`slow_reader.py` 与独立反例 CE1–CE5 全部退出 0。

### 30 秒项目讲述（参考稿，个人经历待确认）

> RelayIM 的 M02 基于 Boost.Asio 实现了多线程 TCP 长连接层。每个连接拥有独立 `strand`、单读链和单在途写队列，异步回调通过 `shared_from_this` 保活会话，并通过不可变 `Frame` 保活在途写缓冲。为了防慢读 OOM，我们在 `asio::post` 前用无溢出原子 CAS 预留单连接和节点双层字节预算，异常或关闭竞争都由 `Frame` 析构自动归还。另外用 1+3 字节组合读区分空闲和整帧超时，并用代次号防旧定时器误杀。

### 90 秒项目讲述（参考稿，个人经历待确认）

> 在接上 M01 的离线协议库后，M02 用单 `io_context` 多线程 + 每会话 `strand` 搭起了真实 TCP 节点 `relay-server`。监听端 `Listener` 把新 socket 显式绑定到原始 `io_context` 避免和监听 strand 耦合，同时做了 1s 滑动窗口限速、最大连接数拒绝和 `accept` 错误 100ms 退避。会话侧重点守住了四个不变量：第一，**单在途写与缓冲保活**——因为 `strand` 只串行回调不串行跨异步操作，我用 `queue_` 配合 `written()` 维持最多一个 `async_write` 在途，在途 `Frame` 由完成回调 `done` 另持一份 `shared_ptr<const Frame>`，哪怕 `stop()` 清空了队列、回调迟到回来也不会悬空或重入；第二，**post 前双层背压**——`send()` 在 `asio::post` 前就用 `n <= limit_ - used` 的无溢出 CAS 依次申请连接和节点预算，第二步失败或关闭丢弃都靠 `~Frame()` 自动归还；第三，**精确超时与代次竞争**——用 1+3 字节组合读在首字节到达时切到整帧截止且头体间不续期，每次重设或关闭递增 `generation_`，防已就绪的旧成功回调误关新阶段；第四，**三级原子 `Gate` 优雅停机**——开发时曾遇到单布尔标志导致 `stop()` 被 `drain()` 吞掉，改为 `accepting/draining/stopped` 后既能限时排空响应，又能立即升级硬关，信号退出时自然收敛 `io_.run()` 并校验 `active=0 bytes=0`。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|`enable_shared_from_this` 与异步共享所有权|异步回调在对象外部作用域结束后才执行，捕获裸 `this` 会导致 UAF；捕获 `shared_from_this()` 确保对象存活至最后一个回调返回|[session.hpp](../../src/net/session.hpp#L23)、[session.cpp](../../src/net/session.cpp#L38-L162)|回调捕获 `this` 或局部缓冲引用，连接关闭后迟到回调直接崩溃|
|Asio `strand` 与组合操作|`strand` 保证同组 handler 不并发（但可能在不同线程执行）；`async_read`/`async_write` 是组合操作，中间会多次发起底层读写，须用 `bind_executor` 绑定执行器|[session.cpp](../../src/net/session.cpp#L68-L93)、[第 164–166 行](../../src/net/session.cpp#L164-L166)|只把外层逻辑放 strand 而没给组合操作绑定 executor，导致内部短写/取消竞态|
|单在途写（write queue）|TCP `async_write` 内部拆成多次 `async_write_some`，两个 `async_write` 重叠会导致两帧字节交错或 UB|[session.cpp](../../src/net/session.cpp#L150-L178)|直接并发调 `async_write`，线上出现两帧 JSON 互相穿插损坏协议流|
|背压、`post` 前预留与无溢出 CAS|仅限制队列长度挡不住已 `post` 未执行的任务堆积；原子预留要防止 `used + n` 回绕|[session_directory.hpp](../../src/net/session_directory.hpp#L18-L24)、[session.cpp](../../src/net/session.cpp#L124-L149)|在 `enqueue()` 才检查预算，慢连接下未执行 `post` 无限堆积导致 OOM|
|定时器取消竞争与代次校验|`cancel()`/`expires_after()` 无法撤回已经触发并排进完成队列的成功回调（此时 `ec == 0`）|[session.cpp](../../src/net/session.cpp#L45-L54)、[timer_demo.cpp](../../tests/net/timer_demo.cpp)|只写 `if (ec) return;`，旧超时在重新 `arm` 后执行并误杀健康连接|
|半关闭、`SIGPIPE` 与多线程优雅停机|对端 `SHUT_WR` 发 FIN 只关闭写方向，仍期待收到前序响应；Linux 写已 RST 的 socket 默认触发 `SIGPIPE`，Asio 使用 `MSG_NOSIGNAL` 转为 `EPIPE`；停机应先关接入、限时排空再自然结束 `io_.run()`|[session.cpp](../../src/net/session.cpp#L56-L63)、[main.cpp](../../src/app/main.cpp#L57-L83)|遇 EOF 直接强关丢弃已排队 `PONG`；收到信号立刻 `io_.stop()` 截断在途操作|

## 3　面试官常见提问及追问

### Q1（基础 / 任务卡首问）：`strand` 已经把会话回调串行化了，为什么还要写队列和单在途写？

- **30 秒参考回答**：`strand` 只保证**handler 不会并发执行**，不保证**异步操作不重叠**。第一次发起 `async_write` 的函数返回后，这个组合写操作仍在操作系统/内核缓冲里“在途”，可能还没发完；此时如果另一条回调也进入 `strand` 并再次调用 `async_write`，两帧字节就会交错损坏协议流。
- **深入解释**：`async_write` 本质是循环调用 `async_write_some` 的组合操作。M02 的 `enqueue()` 仅在 `queue_.size() == 1`（即此前无在途写）时调用 `write_next()`；后续发送只 `push_back` 到 `queue_`，等当前 `written()` 回调弹出队首且队列非空时再拉起下一帧，保证在途写峰值严格为 1 且严格 FIFO。
- **源码/测试证据**：[session.cpp](../../src/net/session.cpp#L150-L178)、[session_tests.cpp](../../tests/net/session_tests.cpp#L122-L149)（`slow_peer_and_concurrent_posts` 打印 `peak=1`）。
- **下一层追问与边界**：为什么写队列里保存 `std::shared_ptr<const Frame>` 而不是普通 `std::string`？因为不可变帧能被 `queue_` 和 `done` 安全共享，不会因为后续 `push_back` 或 `deque` 操作、甚至 `queue_.clear()` 导致底层缓冲失效。

### Q2（基础）：为什么 `Listener::accept_next` 要把 `io_` 传给 `acceptor_.async_accept(io_, ...)`，而不是省略第一个参数？

- **30 秒参考回答**：如果省略第一个参数，新建立的 `tcp::socket` 会默认继承 `acceptor_` 的执行器（监听 strand）。显式传入原始 `io_`，能让新连接脱离监听串行域，每个 `Session` 各自用 `make_strand(socket_.get_executor())` 拿到独立的会话 strand。
- **深入解释**：这样监听端处理 `accept` 限速与错误退避（100ms）时，不会和业务会话的读写/超时回调挤在同一个 strand 里；`Listener` 和各 `Session` 可以在 4 个 `io_.run()` 线程上真正并行。
- **源码/测试证据**：[listener.cpp](../../src/net/listener.cpp#L27-L31)、[session.cpp](../../src/net/session.cpp#L30)。
- **下一层追问与边界**：`Listener::stop()` 里为什么要在持锁区先 `snapshot()`，再到锁外调 `session->drain()`？避免锁顺序倒置或锁内回调扩大临界区；且 `snapshot()` 只拷贝 `weak_ptr`，释放锁后才 `lock()` 升级，避免延长已关闭会话的生命周期。

### Q3（基础）：定时器调用 `cancel()` 或 `expires_after()` 后，为什么回调里不能只检查 `if (ec) return;`？

- **30 秒参考回答**：因为在多线程 `io_context` 上，旧定时器可能正好刚刚到期、回调已经被投递到完成队列里（`ec` 已经确定是成功 `0`），正排队等待 strand 执行。此时 `expires_after()` 无法把队列里的旧回调撤回，等它轮到执行时 `ec == 0`，如果只看 `ec` 就会把新阶段的健康连接误关。
- **深入解释**：M02 在 `arm()` 与 `close()` 中都执行 `++generation_`，并在 `async_wait` 的 lambda 里按值捕获当时的 `generation`。旧成功回调即便迟到进入 strand，也会因为 `generation != self->generation_` 直接返回，不计 `timeouts_` 也不调用 `close()`。
- **源码/测试证据**：[session.cpp](../../src/net/session.cpp#L45-L54)、[第 208 行](../../src/net/session.cpp#L208)；审核反例 CE3 实证 10 轮短超时与 `drain/stop` 竞态下 `closed == 1`、`timeouts <= 1`。
- **下一层追问与边界**：为什么不用 `cancel()` 返回值判断？`cancel()` 返回 0 只能说明当前没有被取消的挂起等待，既无法区分“已经触发排队”还是“从未挂起”，也不能阻止已入队回调运行。

### Q4（项目追问）：为什么字节预算要在 `asio::post` 之前预留，而不是在 strand 的 `enqueue()` 里检查？如果第二步节点预算失败或连接正好关闭，怎么保证 0 泄漏？

- **30 秒参考回答**：如果等到 `enqueue()` 才检查预算，慢连接场景下外部生产者线程每秒可以向 `io_context` 投递几十万个尚未执行的 `post` 任务，每个任务都带着整帧 `std::string`，堆内存会先被打爆。把预留提前到 `post()` 之前，预算就同时管住了“已入队”和“在 post 队列中未执行”的全部字节。
- **深入解释**：
  1. `ByteBudget::reserve(n)` 用 `while (n <= limit_ - used)` 做 `compare_exchange_weak`，避开 `used + n` 无符号加法溢出（审核 CE2 已测 `SIZE_MAX` 与 `SIZE_MAX - used + 1`）。
  2. `Session::reserve()` 先扣连接预算 `budget_` 并赋给 `frame->local`，再扣节点预算 `directory_->budget()` 并赋给 `frame->node`；若第二步失败直接返回空 `Pending`，局部 `shared_ptr<Frame>` 析构自动通过 `~Frame()` 释放已扣的连接预算。
  3. 若 `send()` 预留成功返回 `true`，但任务进 strand 时连接已进入 `closed`（或尚未进入 `open`，见审核 R2），lambda 丢弃 `frame`，同样由 `~Frame()` 归还两层预算。
- **源码/测试证据**：[session_directory.hpp](../../src/net/session_directory.hpp#L18-L25)、[session.cpp](../../src/net/session.cpp#L16-L26)、[第 124–149 行](../../src/net/session.cpp#L124-L149)、[session_tests.cpp](../../tests/net/session_tests.cpp#L151-L174)。
- **下一层追问与边界**：这套预算包含哪些内存、不包含哪些？**包含**待发送与在途帧的头+正文编码字节（含尚未执行的 `post`）；**不包含**读缓冲 `body_`（单连接收到 65536B 后容量保持至关闭，上限约 `max_connections * 64KiB`）、`deque` 元数据及内核 TCP 发送缓冲。

### Q5（项目追问）：当写操作卡在半路时调用 `stop()`，会先清理写队列，此时在途帧缓冲区会不会悬空？迟到的写完成回调（甚至是成功回调）回来后会发生什么？

- **30 秒参考回答**：不会悬空。`write_next()` 生成的完成回调 `done` **额外捕获了一拷贝 `std::shared_ptr<const Frame>` 和 `self`**。`close()` 执行 `queue_.clear()` 只释放还没发出的排队帧；仍在途的那一帧被 `done` 死死保活，直到写操作完成或取消回调回来才析构并归还预算。
- **深入解释**：在 `written(ec)` 开头第一行就是 `if (state_ == State::closed) return;`。即便迟到的回调带着 `ec == {}`（**成功**！因为操作系统/替身可能在 `close()` 刚执行完的瞬间已经把数据拷进了缓冲），它也不会对已经被清空的 `queue_` 调用 `pop_front()` 或重新发起 `write_next()`。随后 `done` 离开作用域，触发 `~Frame()` 把那最后一帧的字节精确归零。
- **源码/测试证据**：[session.cpp](../../src/net/session.cpp#L156-L178)、[第 202–214 行](../../src/net/session.cpp#L202-L214)；[session_tests.cpp](../../tests/net/session_tests.cpp#L78-L99)（`stop_keeps_inflight_until_late_callback`）；审核 CE1（50 轮 4 线程成功回调竞态压测）。
- **下一层追问与边界**：在 M02 中如果写端是 `tests/net/session_tests.cpp` 的 `HeldWrite`（只存 `asio::const_buffer` 裸视图不拷贝数据），`stop()` 后再 `s.reset()`，此时读取 `held.bytes()` 依然合法吗？合法，且 `directory->bytes()` 在此刻仍等于 `first.size()`（7B），直到 `held.complete()` 返回后才归零。

### Q6（项目追问）：为什么不用“收到 `SIGINT` 直接调用 `io_context::stop()`”来退出？为什么用“1+3 字节组合读”实现首字节与整帧超时？

- **30 秒参考回答**：直接 `io_context::stop()` 会把所有正在排空写出的合法响应（以及未来 M03+ 正在提交的数据库事务回调）当场截断，且很难通过 `active=0 bytes=0` 自检是否有泄漏。1+3 字节组合读则是因为“一口气读满 4 字节头”无法在**第 1 个字节到达**的瞬间把 60s 空闲超时切换成 10s 整帧截止。
- **深入解释**：
  - 正常停机流程：`signals_.async_wait` → `listener->stop()`（关 `acceptor_`、取消重试定时器、锁外逐个 `drain()`）→ 各会话在 `limits_.drain`（2s）内写完队列或超时关闭 → 所有异步句柄耗尽后 `io_.run()` 自然返回 → `join` 全部工作线程 → 断言 `active == 0 && bytes == 0`。仅在启动/运行抛异常时才用 `io_.stop()` 兜底。
  - 开发时遇到的真实 bug：初版共用单个布尔关闭标志，导致 `drain()` 期间调用 `stop()` 被吞掉；改为三级原子 `Gate{accepting, draining, stopped}` 后，`stop()` 可随时将 `draining` 升级成 `stopped`。
  - 1+3 字节组合读：`read_first` 挂 `idle` 读 1 字节；成功到达立刻 `arm(frame)` 再读剩余 3 字节；`read_rest` 拿到合法长度进入 `read_body` 时**不再 `arm()`**，确保整帧截止不重置。
- **源码/测试证据**：[main.cpp](../../src/app/main.cpp#L57-L83)、[session.cpp](../../src/net/session.cpp#L65-L94)、[tcp_tests.py](../../tests/net/tcp_tests.py)（`test_frame_deadline_does_not_restart_at_body`）。
- **下一层追问与边界**：为什么 `close()` 中 `shutdown_both` 后直接 `close()`，在跨机/代理遇到 `UNSUPPORTED_VERSION` 后紧跟粘包数据时有什么边界风险？如果内核接收缓冲仍有未读数据，Linux `close()` 可能发送 TCP `RST`（见审核 R3），M07/M10 经过代理时需重点关注。

## 4　现场手写或画图

### 题 1（画图 + 手写，来自 M02 任务卡）：画出 `self`、`queue_`、`Frame` 与 `socket_` 所有权图，并手写 `write_next()` / `written(ec)` / `close()`

- **输入前提**：`Session` 继承 `enable_shared_from_this<Session>`，成员含 `socket_`、`strand_`、`timer_`、`state_`、`gate_`、`generation_`、`queue_`（`deque<shared_ptr<const Frame>>`）、`directory_`、`id_`。
- **要求**：
  1. 画出 `SessionDirectory`（`weak_ptr`）、`queue_`、`done` 回调、`Frame`（含 `local`/`node` 预算指针）与 `socket_` 的所有权箭头；
  2. 手写 `write_next()`、`written(ec)` 和 `close()` 核心逻辑（约 30 行）。
- **失败判据**：`done` 漏捕获 `self` 或 `frame`；`written()` 忘记在 `pop_front()` 前检查 `state_ == closed`；`close()` 忘记 `++generation_` 或尝试清空仍在被取消读引用的 `body_`；在 `SessionDirectory` 存 `shared_ptr` 形成循环引用。
- **参考解答**：图见 [M02.md](M02.md) 第 2 节与第 3.3 节，源码见 [session.cpp](../../src/net/session.cpp#L156-L178)、[第 202–214 行](../../src/net/session.cpp#L202-L214)。
- **本人答案**：待本人独立完成并另存至 `docs/learning/M02-personal.md`。

### 题 2（手写）：手写无溢出的原子 `ByteBudget::reserve` 与两步预留 `Session::reserve`

- **输入前提**：单层 `ByteBudget` 含 `const std::size_t limit_` 与 `std::atomic<std::size_t> used_{0}`；会话拥有 `budget_` 与 `directory_->budget()`。
- **要求**：写出防无符号加法溢出的 CAS 循环及两步预留逻辑，保证第二步失败时第一步自动归还。
- **失败判据**：写成 `while (used + n <= limit_)`（`SIZE_MAX` 下溢出回绕）；第二步失败忘记归还第一步；`compare_exchange_weak` 失败后没更新 `used`。
- **参考解答**：见 [M02.md](M02.md) 第 4 节“关键代码 1”及 [session_directory.hpp](../../src/net/session_directory.hpp#L18-L24)、[session.cpp](../../src/net/session.cpp#L124-L135)。
- **本人答案**：待本人独立手写并另存至 `docs/learning/M02-personal.md`。

## 5　复习安排

- **当天**：读完 [M02.md](M02.md) 并脱稿口述 90 秒项目讲述，完成 M02-B 双终端复测。
- **第 3 天**：遮住文档重画“所有权图 + `send` 到迟到回调时序图”，独立手写 `write_next()` / `written()` 与 `ByteBudget::reserve()`。
- **第 7 天**：按 Q1–Q6 逐题自测追问，重点回答“如果去掉 `generation_` 或把预算检查移进 `enqueue()` 会怎样失败”。
- **记录位置**：本人原答、错误修正与简历草稿（须等本人实际复测与理解确认后整理）另存至 `docs/learning/M02-personal.md`。
