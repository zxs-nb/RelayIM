# 12　开源阅读与官方资料

核对日期 2026-12-26。固定版本源码优先；动态文档若更新，以项目锁定版本的头文件和测试为准。以下资料用于选型与 API 校对，没有复用这些项目的业务源文件，也没有采信第三方性能数字。

## 优先读的源码

|阅读入口|重点|自己要补的内容|
|---|---|---|
|[Boost.Asio 1.92 chat_server.cpp](https://github.com/boostorg/asio/blob/boost-1.92.0/example/cpp11/chat/chat_server.cpp#L73-L165)|头体分读、self 保活、队列首次入队才发起写|多线程串行化、限额、可恢复消息、关停|
|[Boost.Beast shared_state.cpp](https://github.com/boostorg/beast/blob/boost-1.92.0/example/websocket/server/chat-multi/shared_state.cpp#L37-L60) 与 [websocket_session.cpp](https://github.com/boostorg/beast/blob/boost-1.92.0/example/websocket/server/chat-multi/websocket_session.cpp#L84-L135)|锁中建立弱引用快照，锁外投递，共享不可变消息，串行写|将这种生命周期设计用于 TCP，首版不引入 WebSocket|
|[Boost.MySQL 连接池源码](https://github.com/boostorg/mysql/blob/boost-1.92.0/include/boost/mysql/connection_pool.hpp) 与 [参数](https://github.com/boostorg/mysql/blob/boost-1.92.0/include/boost/mysql/pool_params.hpp)|async_run、async_get_connection、thread_safe 的边界|事务对象独占连接、截止时间与错误出口|
|[Boost.Redis C++17 例子](https://github.com/boostorg/redis/blob/boost-1.92.0/example/cpp17_intro.cpp) 与 [订阅示例](https://github.com/boostorg/redis/blob/boost-1.92.0/example/cpp20_subscriber.cpp)|前者看回调，后者只读订阅状态和响应消费|把订阅流程写成 C++17 回调，测试重连取消|
|[Redis request.hpp](https://github.com/boostorg/redis/blob/boost-1.92.0/include/boost/redis/request.hpp) 与 [connection.hpp](https://github.com/boostorg/redis/blob/boost-1.92.0/include/boost/redis/connection.hpp)|subscribe 与普通 push 的跟踪区别，async_receive2 的并发与取消要求|不能假设重连会补发过去的通知|

## 比较对象

- [llfcpro](https://github.com/yqkgwxQl/llfcpro) 提供全栈 IM 和多服务参考。[async_mqtt](https://github.com/redboltz/async_mqtt) 展示协议与 I/O 的分离。[cppq](https://github.com/cantrepro/cppq) 展示 Redis 任务队列和工作者模型。这里对三者使用的是公开 README 层面的比较。
- 课程业务来源见 [入口](https://github.com/fixbug666/chatserver/blob/master/src/server/chatserver.cpp#L50-L59)、[登录与离线记录](https://github.com/fixbug666/chatserver/blob/master/src/server/chatservice.cpp#L102-L155)、[私聊路径](https://github.com/fixbug666/chatserver/blob/master/src/server/chatservice.cpp#L250-L275)。核对时前两份源码文件的 Git blob 前缀分别为 b462a2c8 与 f420147b。master 可能变化。

## 工程依据

- [Boost 1.92.0 发行版](https://www.boost.org/releases/1.92.0/)、[Asio](https://www.boost.org/library/1.92.0/asio/)、[JSON](https://www.boost.org/library/1.92.0/json/)、[MySQL](https://www.boost.org/library/1.92.0/mysql/)、[Redis](https://www.boost.org/library/1.92.0/redis/)、[Ubuntu Noble 默认 Boost](https://packages.ubuntu.com/noble/libboost-dev)。
- [strand 语义](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/core/strands.html)、[async_write 组合操作](https://www.boost.org/doc/libs/1_92_0/doc/html/boost_asio/reference/async_write/overload2.html)、[Redis Pub/Sub 交付语义](https://redis.io/docs/latest/develop/pubsub/)、[MySQL 锁定读](https://dev.mysql.com/doc/refman/8.4/en/innodb-locking-reads.html)、[InnoDB 错误处理](https://dev.mysql.com/doc/refman/8.4/en/innodb-error-handling.html)。
- [libsodium 密码哈希](https://doc.libsodium.org/password_hashing/default_phf)、[Nginx TCP 代理](https://nginx.org/en/docs/stream/ngx_stream_proxy_module.html)。
- [Codex 仓库指令](https://developers.openai.com/codex/guides/agents-md/)、[Antigravity 规则](https://antigravity.google/docs/rules/)、[GitHub Spec Kit](https://github.com/github/spec-kit)。本项目只采用仓库内共享约定、先写规格再实现和留存验收证据的做法，无需安装额外编排框架。
