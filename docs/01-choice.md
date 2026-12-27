# 01　立项与选型

## 建议立项为可靠消息服务

选择 IM 的原因是可以在两台终端上直接看见故障后果。先做能恢复的单聊，再做群聊。第一段面试叙述只需解释一次丢回包、一次重试和两行数据库证据。即使去掉聊天界面，核心仍能独立测试。项目名 RelayIM 是暂定名。

下面按相同问题评价候选。来源是仓库自述和标注的示例源码，未对第三方仓库跑过基准测试。评价是对个人项目投入的判断。

|方向与参考|Boost 适配|可靠性问题|主要成本|结论|
|---|---|---|---|---|
|新写可靠 IM，参考 boostorg/asio 与 boostorg/beast|网络、数据库、通知可共用执行器模型|回包丢失、游标跳读、跨节点恢复|异步事务、小群扇出|首选，能同时展示网络和业务数据|
|改编 llfcpro 类全栈 IM|已有 Asio 和 Beast|会话分配与服务间调用失败|Qt、网关、RPC 和多语言构建抢占工期|只比较路由思路，放弃整仓移植|
|基于 redboltz/async_mqtt 做设备消息网关|原生 C++17 与 Asio|离线会话、QoS、会话重建|先吃透 MQTT 互操作与状态机|投 IoT 或中间件时优先考虑|
|参考 cantrepro/cppq 写分布式任务服务|需要另写 Boost 接入与执行层|消费者崩溃、租约过期、重复副作用|要定义任务幂等与失效边界，长连接演示较弱|备选，适合偏调度方向|

**为什么不直接 fork**　官方示例能解释一条读链、一条写链和弱引用快照。完整项目往往连客户端、构建方式、数据库和服务拆分一同带入。自行写协议、事务与故障测试，更容易说明哪些决定是自己做的。只保留参考链接，复用源文件前另核对许可证和署名要求。

## 已有课程中的三个业务问题

仅作为需求对照。查看 fixbug666/chatserver 的 master 快照时，chatserver.cpp 的消息入口把当前缓冲整体交给 JSON，chatservice.cpp 的 login 在构造响应时删除离线记录，oneChat 按本机、远端与离线选择不同路径。新项目分别用显式帧边界、可回放收件箱、统一持久化路径验证这三个问题。服务端不复制旧类或代码。详细位置见 [来源](sources.md)。

## 技术栈与学习负担

|领域|选用|理由与可替换边界|
|---|---|---|
|运行环境|Ubuntu 24.04，GCC，CMake + Ninja，C++17|用 target 管理依赖，关闭编译器扩展，Debug 与 Release 分开。保留 C++11 的 RAII、移动语义、lambda、智能指针、线程和条件变量|
|网络|Boost 1.92.0 的 Asio、System、JSON|固定同一发行版。一个 io_context + 多个 run 线程，每连接 strand。头体分段读，按字节限流。C++17 用 optional、variant 和 string_view，跨回调必须拥有数据|
|数据|Boost.MySQL + MySQL 8.4 LTS / InnoDB|异步连接池、预处理与事务。先学连接租借和回滚，再写消息服务。生产迁移策略与课程版 SQL 无绑定|
|通知|Boost.Redis + Redis 7.x 独立测试实例|C++17 可用；仅发送唤醒提示，断开时降级。是否换为 Streams 由实测恢复目标决定|
|工程|Boost.Test + CTest，Git，Compose，CI，ASan、UBSan、TSan|单测先跑，数据库与故障实验分层。锁具体镜像摘要和构建环境。CI 可选 GitHub Actions|
|配套|libsodium、OpenSSL、Python 3 标准库、SQLite、Nginx stream|密码哈希、TLS 依赖、测试客户端本地存储、TCP 入口。Python 不承载服务端逻辑|
|按需扩展|Boost.Beast、指标抓取、事务发件箱|只有已有测量能说明需求时再加。首版不用 Kafka、分布式锁、服务注册中心或自研 RPC|

## 依赖落地

Ubuntu 24.04 默认 Boost 开发包是 1.83 系列。Boost.Redis 从 1.84 开始随 Boost 发布，要求 C++17。目标采用固定 1.92.0 源码发行版和独立构建前缀。记录实际版本与来源摘要，禁止把系统头和自编译库混起来。先探测，保留现有开发环境。

```bash
g++ --version
cmake --version
ninja --version
grep BOOST_LIB_VERSION /usr/include/boost/version.hpp
dpkg-query -W 'libboost*-dev' libssl-dev libsodium-dev
docker compose version
```

当前已在本机以独立前缀安装并验证 Boost 1.92.0，M00 使用 CMake CONFIG 精确版本方式集成，具体路径和证据边界见 [本机工具链](local-toolchain.md)。如未来重建工具链，使用同一官方发行版并核对来源及校验值。检查 Boost::asio、Boost::json、Boost::mysql、Boost::charconv、Boost::redis、Boost.Test、Threads、OpenSSL 的实际目标与传递链接。使用 Redis 独立编译方式时只在一个实现文件包含 boost/redis/src.hpp。CI 要真正实例化并链接相关对象，仅检查头文件存在无法发现漏链。若系统已经有 MySQL 8.0，优先用隔离容器验证 8.4，无需覆盖原数据库。

## 面试收益怎么判断

拿一个陌生读者做测试。让他仅看启动步骤和失败日志，判断这条消息是否已提交、能否原键重试、接收者下次从哪里继续。如果还需要开发者口头补充，优先改日志、协议和验收文档。岗位匹配以 Linux、TCP、并发、SQL、缓存和测试能力来解释，不推断某个 Boost 组件的公司使用率。
