# 02　架构、类与线程

## 部署与数据流

两个独立的 relay-server 进程 A 和 B，共用一个 MySQL 主库和一个可降级 Redis。客户端通过 Nginx stream 进入任一节点；测试端口可定向连接 A 或 B。负载均衡按 TCP 连接工作，旧连接断开后由客户端主动重连。测试时禁止把端口暴露到公网。

|顺序|责任方|行为与完成条件|
|---|---|---|
|1|发送客户端|将待发命令及稳定键写入本地待发箱后发送，保存到收到最终结果|
|2|节点 A|校验登录态、字段与限额，把命令交给 SendMessage，用一条数据库连接开启事务|
|3|MySQL|消息、收件人序号和收件箱行一起提交。失败回滚，结果未知按原键重试|
|4|节点 A|提交成功后独立调度 STORED 响应与本地、Redis 通知，任一通知失败均不撤销消息|
|5|节点 B|收到提示，在本地连接表找出 B 用户的会话，投递 CHANGED。即使漏掉提示，客户端仍会定时同步|
|6|接收客户端|SYNC 分页读取自己的收件箱，本地事务落地后推进游标。界面以已提交记录作为数据源|

## 代码边界

|建议路径与类|对象拥有的状态|对外能力与限制|
|---|---|---|
|src/app · ServerApp|io_context、线程、监听器、池、注册表、退出协调器|main 只装配依赖、加载配置和处理信号，应用对象活到回调排空|
|src/net · Listener、Session|acceptor；单连接 socket、strand、timer、头体区、写队列、登录态|start、send、stop 都串行进入所属执行器。Session 不懂 SQL|
|src/protocol · FrameCodec、CommandParser|协议常量、字节序、校验规则|字节与领域命令互转，返回显式错误，不持有 socket|
|src/application · AuthService、SendMessage、SyncInbox、GroupService|注入的接口及策略|处理用例和权限，返回结构化结果，不把 JSON 或 SQL 暴露给领域层|
|src/domain · Message、Recipient、SendKey、Cursor|值对象和约束|用构造函数校验，将不可变的消息意图与变化中的投递状态分开|
|src/storage · MySqlMessageStore、AppendOperation|连接池引用；一次事务的租约、绑定值、阶段、诊断与完成函数|append 是原子边界，不让业务代码自行组合三次独立写。分页读取独立接口|
|src/notify · SessionDirectory、RedisNotifier|本机 uid 到多会话弱引用；两个 Redis 连接、订阅响应、待发提示|一个组件定位本机连接，另一个只处理通知。都不决定消息是否已持久化|
|clients/cli、tests、deploy|Python 命令行和 SQLite、测试夹具、Compose 与代理配置|通过协议观察系统，禁止用测试客户端直接写业务表来假装发送成功|

依赖方向由应用层定义端口，MySQL 和 Redis 适配器实现，main 注入。只在存在外部副作用或替身需求处抽象。避免为每张表造基类、给每个类都加单例。示意接口需在模块开始时与实际类型同步。

```cpp
class IMessageStore {
public:
    using Done = std::function<void(AppendResult)>;
    virtual ~IMessageStore() = default;
    virtual void asyncAppend(SendCommand cmd, Done done) = 0;
};
class INotifier {
public:
    virtual ~INotifier() = default;
    virtual void hint(UserId recipient) = 0;
};
```

约定异步函数移动接收命令，完成回调仅一次，投递到约定执行器，禁止在持锁区直接回调上层。成功或失败都必须有出口。通知是可丢弃的优化，消息提交与通知生命周期独立。

## 线程与资源

- 初始用一个 io_context，先单线程跑通，再以 2 和 4 个 run 线程回归。strand 保证同组处理函数不会并发执行，线程可能变化。外部调用、操作发起、定时器取消、完成处理和关闭都经过同一 strand，组合操作使用 bind_executor 或正确的关联执行器。
- Listener 创建 shared_ptr 后调用 start。异步读写捕获有效 self。写队列保存不可变帧，写回调额外持有在途帧，直到完成才能回收。等待数据库的回调只保留 weak_ptr 和连接代次。回包时回到会话 strand，再检查连接仍有效且身份未变。
- SessionDirectory 按 uid 和连接编号登记 weak_ptr。持互斥锁只复制目标快照，锁外 lock 再 post。关闭时按二元组精确删除，清理过期弱引用。同账号旧连接迟到的关闭事件不得影响新连接。
- 每条连接至多一条读链、一条写链。读满 4 字节校验长度后再分配，读够消息体再解析。M02 先限制每会话只处理一个业务命令，处理完成再读下一帧。独立推送可插队，客户端按 rid 匹配。并行执行命令留到测出瓶颈之后。
- send 在进入 post 前预留字节预算，按帧头加正文计费，包含已投递但还没执行的任务。用原子计数或小锁防溢出，预留失败合并提示或关闭慢连接，预留令牌随帧 RAII 释放。初值每连接 256 KiB，节点总计 64 MiB，另设连接上限 512 和连接建立速率限制。队列内存与读缓冲分开统计。
- 密码计算放到有界 CPU 工作池，按单次哈希的实测内存限制并发。Boost.MySQL 用异步接口，pool_params.thread_safe=true，启动一次 async_run。每次租到的连接只允许一个事务状态机使用，所有状态变化串行。限制等待队列，获取超时返回 BUSY。池线程安全不保证被租连接可并发操作。
- Boost.Redis 的发布和订阅各自用独立连接与 strand。用 async_run(cfg, handler) 并观察退出；设置长寿命接收对象，使用 request::subscribe 追踪订阅、async_receive2 循环读取。每次立即消费、复制必要数据并清空响应，检查 Redis 返回的错误。不得把指向响应的 view 留到下个回调。关闭时显式取消挂起接收，回收前等待完成。
- 所有阈值均为可配置的测试起点。记录活动连接、排队字节、在途事务、定时器超时、重复键、通知失败、同步滞后和线程数。日志只保留 rid、节点、阶段、耗时、错误类别与脱敏 ID，不记口令、连接串和正文。

## 关闭与超时

会话按 Created → Open → Closing → Closed 转移。Open 内含匿名、认证中、已登录三个身份状态。关闭只进入一次，先停止新操作，移除注册、取消 timer、取消并关闭 socket。错误回调碰到 Closing 只做资源结算，绝不重新读写。EOF 结束连接，残帧不交付。定时器回调检查代次，避免取消前已排队的旧超时误杀新状态。

首版空闲上限 60 秒，测试客户端每 20 秒 PING，帧接收从首个头字节起最多 10 秒。若用整头 async_read 无法观察首字节，可先读 1 字节再读其余 3 字节，或采用等价的有界解析器。等待 SQL 时使用独立截止时间。停机时先停止接入并摘除就绪标志，限时排空事务与响应，再停通知、池和工作线程，释放 work guard 并 join。超过截止时间时记录未决键，客户端以同一键恢复。不要一收到信号就 stop 整个事件循环。

## 评审时画出这四条链

|起点|资源所有者|完成或取消时的判据|
|---|---|---|
|read_header → read_body|Session 持有头体区与 self|短读不产生业务消息，非法长度在分配前终止|
|send → write_next|预算令牌、不可变帧、Session|一次只发起一个 async_write；在途数据稳定；失败也归还预算|
|asyncAppend → finish|AppendOperation 持有租约和命令|一次完成，掉线不破坏已提交事务；过期会话不收包|
|async_receive2 → hint|RedisNotifier 持有响应|只存在一个在途接收；断线、取消和重订阅可测|
