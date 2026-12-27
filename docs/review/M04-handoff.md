# M04 第 1 轮开发交接

**REVIEW，关键验证受阻。** 分支 `feat/m04-auth`，起始工作区干净。HEAD、本地 main、origin/main 和保留的 feat/m03-database 同为 `b74f1957786079e3e7c11a7ff518eb931e6baaf7`。`git merge-base --is-ancestor feat/m03-database main` 退出 0，M03 已由本人放行并归档。r1 待本人提交，agy 从实际 HEAD 记录候选，预期报告为 `docs/review/M04-r1.md`。尚无审核、本人复测或放行结论。

## 变更与调用入口

|位置|范围和必要性|
|---|---|
|[auth_service.hpp](../../src/auth/auth_service.hpp)、[auth_service.cpp](../../src/auth/auth_service.cpp)|AuthService 注入 UserStore、CpuPool。一次 Request 持有数据与回调。PasswordHasher 在 CPU 工作线程上执行 libsodium 哈希或校验。|
|[mysql_users.hpp](../../src/auth/mysql_users.hpp)、[mysql_users.cpp](../../src/auth/mysql_users.cpp)、[001](../../db/migrations/001_users.sql)、[002](../../db/migrations/002_inbox_head.sql)|MySqlUsers 使用 M03 的 Statement 和 async_transaction。只追加 users、inbox_head，M03 存储实现和 000 不变。|
|[command_parser.hpp](../../src/protocol/command_parser.hpp)、[command_parser.cpp](../../src/protocol/command_parser.cpp)|原解析器仅允许 PING，必须在同一重复键和版本检查后接入两种认证命令。|
|[listener.hpp](../../src/net/listener.hpp)、[listener.cpp](../../src/net/listener.cpp)、[session.hpp](../../src/net/session.hpp)、[session.cpp](../../src/net/session.cpp)|Listener 传递认证依赖，Session 串行接收命令、检查连接并绑定身份。原写队列和字节预算复用。|
|[session_directory.hpp](../../src/net/session_directory.hpp)、[session_directory.cpp](../../src/net/session_directory.cpp)|在现有连接号记录中增加 uid 和累计登录数，提供按 uid 过滤的弱引用快照，沿用按唯一连接号清理。|
|[main.cpp](../../src/app/main.cpp)、[共享实验配置](../../src/app/lab.hpp)、[旧入口](../../tests/db/lab.hpp)、[Compose](../../deploy/lab.yml)|同一可执行文件以 `--auth 1` 装配认证。将原 M03 实验连接参数提取供节点和测试共用，旧测试保留命名空间别名。实验目录可选，默认值保持 M03。|
|[CLI](../../clients/cli/main.py)、[测试目录](../../tests/auth/)、[CMake](../../CMakeLists.txt)|复用 tools/wire.py。交互命令、两个伪终端、真实回环与 MySQL 夹具分别验证。引入目标级 libsodium，集成用例和 M03 共享资源锁。|
|[协议](../../contracts/protocol.md)、[存储](../../contracts/storage.md)、[总手册](../testing/manual.md)、[M04 手册](../testing/M04.md)、本交接及[进度](../../tracking/status.md)|记录行为、兼容性、开发者证据和恢复步骤。|

仅交付 M04。未接入消息、同步、通知、多节点、SQLite 或账号管理功能。未改既有 Git 历史、系统配置、原有数据库和 Redis，没有调用其他 AI。

## 关键取舍与复核点

1. **并发同名和部分失败**　不预查。唯一键决定胜者。注册先插用户，再在同一租约使用 LAST_INSERT_ID() 插入头行。以 COMMIT 成功为界，返回首条结果的自增 ID。首条重复键映射 NAME_TAKEN，提交结果不明保留 UNKNOWN。登录只从数据库返回的记录取 uid，未找到账号也做一次同档 CPU 计算。数据库返回后才调度校验，避免在计算期间持有租约。
2. **资源与退出**　单次内存参数 64 MiB，本机选两线程同时计算，哈希工作区约 128 MiB，进程还有其他开销。提交前 CAS 限制运行和排队总数 8，超额 BUSY。数据库池最多 4、待租借 32，租借 2 秒、事务 4 秒。CPU 任务持有 I/O work guard 至投递完成。应用拥有依赖至 run 线程退出，关停时停止接入、排空会话、取消池，CPU 析构 join。没有依赖 detach 管理 CPU 退出。
3. **迟到结果**　会话暂停下一次读，timer 保活且限制等待，认证回调只捕获弱引用。回到同一 strand 检查 open、gate 和匿名身份。每条连接只有一个会话对象、一次在途命令，没有重置复用连接身份的入口。在 Linux 用零等待 poll 检查 FIN、挂断和错误，防止暂停读时遗漏已到达的断线。掉线可能到下一阶段回调或超时才被观察到。提交 SQL 后的断线无法保证撤销建号，按协议用 LOGIN 核对。
4. **目录**　节点只有一个监听器，连接 ID 在该监听器内单调分配。用单表扫描获取 uid 快照，避免维护两个索引的一致性，按默认 512 连接上限评估。旧连接关闭只删自身条目。累计 logins 可检测短暂误绑定。会话 uid 仅在验证成功后写入，REGISTERED 不改变身份。
5. **输入和日志**　终端禁止回显降级和口令参数。CLI 的 status 发 PING 后显示本地状态，服务端身份由再次登录的错误和目录测试独立核对。代码覆盖哈希输入工作副本和已解析帧缓冲，不承诺消除 JSON、Python 或运行库中的全部内存副本。本地 TCP 没有应用层 TLS，仅用于隔离测试。

## 实验、负向证据和交接边界

先单独编译 [hash_demo.cpp](../../tests/auth/hash_demo.cpp)，预期正确输入可验、改一个字节后拒绝，输出两段耗时、内存参数与峰值。旧解析库对 [parser_test.cpp](../../tests/auth/parser_test.cpp) 的合法认证请求触发失败断言。后续按 [service_test.cpp](../../tests/auth/service_test.cpp) 验证饱和、失效、同一 uid 两连接以及嵌入零字节的口令。真实夹具入口为 [mysql_test.cpp](../../tests/auth/mysql_test.cpp)、[session_test.cpp](../../tests/auth/session_test.cpp) 及 [cli_test.py](../../tests/auth/cli_test.py)。

完整配置、测试命令、数量和退出码见[开发者实测](../testing/M04.md#开发者实测)。本轮沙箱拒绝 socket，自动审批也拒绝 Docker 状态查询和单独回环测试。仅离线证据可用，真实 M04-A、M04-B 联调、M04-C 的 TCP 反例及服务端日志检查仍缺实测。请在已有授权的项目隔离环境中按手册先跑 M04 再跑全量，保留真实输出。未模拟 COMMIT 回包丢失、进程宕机或多节点。不得以脚本响应或旧模块 PASS 代替当前候选证据。正式学习资料待 agy 最终 PASS 后整理。
