# M03 第 1 轮开发交接

分支 `feat/m03-database`，起始基线 `4803022aa253d0df1286c9a6d94c97d39aaaccb1`。开工时工作区干净，HEAD、本地 `main`、`origin/main` 和 M02 保留分支均指向同一版本，`git merge-base --is-ancestor feat/m02-network main` 退出 0。M02 已由本人放行并归档。r1 候选待本人提交，agy 从实际 HEAD 记录候选完整哈希，报告预期路径为 `docs/review/M03-r1.md`。

- 交付 MySQL 8.4 租借、事务提交与回滚、数据库版本迁移及专用 Compose 夹具。
- `MySqlRuntime` 管理池和有界等待，`Transaction` 持有租约及结果，`migrate` 在独立连接上执行版本清单。
- 事务内一条连接、每次一条在途 SQL，应用侧成功结果以 COMMIT 确认为界。租约一律带重置归还。
- 作用域为存储底座。库中只有迁移元数据和独立夹具，网络层仍使用 M02 的入口，账号、业务表与业务响应归后续模块。
- 首批失败用例包含重复键导致第二条写失败、池超额及租借超期、锁定读取消、迁移 SQL 失败与旧清单访问新库。

## 变更与入口

|位置|评审核对点|
|---|---|
|[mysql_runtime.hpp](../../src/storage/mysql_runtime.hpp)、[mysql_runtime.cpp](../../src/storage/mysql_runtime.cpp)|构造启动一次 `async_run`。`async_acquire` 在 post 之前占待租借额度，接受后回调一次，超额直接返回 false。绝对期限涵盖 post 阶段。池及连接执行器共享外层 strand，池自身也开启 `thread_safe`；timer、取消和 SQL 回调经同一外层串行。关池标记阻止迟到的租借成功，已有租约可以由持有方完成后归还。|
|[transaction.hpp](../../src/storage/transaction.hpp)、[transaction.cpp](../../src/storage/transaction.cpp)|`Statement::bind` 持有 SQL 模板与参数副本；`Transaction` 顺序设置隔离、BEGIN、执行步骤、COMMIT。记录原错误阶段与回滚状态。成功提交才转交拥有数据的 results。|
|[migrations.hpp](../../src/storage/migrations.hpp)、[migrations.cpp](../../src/storage/migrations.cpp)、[迁移引导](../../db/migrations/000_schema_migrations.sql)|进程外运行的同步迁移入口；预读文件、检查连续编号，在一条专用连接上锁、校验账本、按序执行并逐条记账。显式开启 autocommit。当前仓库只有版本账本引导脚本。|
|[Compose](../../deploy/lab.yml)、[迁移测试库初始化](../../deploy/m03-init.sql)|MySQL 8.4、回环端口、独立卷、仅专库测试账号及忽略目录口令。迁移回归独用第二个 schema。|
|[锁等待 Demo](../../tests/db/lock_demo.cpp)、[db_tests](../../tests/db/db_tests.cpp)、[db_migrate](../../tests/db/migrate_main.cpp)、[测试连接配置](../../tests/db/lab.hpp)|两连接锁定读、事务与复租、池满时的真实 TCP、迁移并发与故障账本；CLI 可独立执行当前迁移清单。|
|[CMake](../../CMakeLists.txt)、[存储契约](../../contracts/storage.md)、[双终端手册](../testing/M03.md)、[手测总入口](../testing/manual.md)、[进度](../../tracking/status.md)|C++17 构建，显式开启 MySQL 集成注册后用标签 M03。契约补充边界与恢复规则，手册保留本人记录。|

## 实现取舍与评审反例

1. **等待预算**　只让已占额度者进入 post 与池等待队列，回调前归还等待额度。达到上限的返回值等价于 BUSY，请求已接受时由回调报告状态。连接建立失败直至期限的情况也可以表现为 BUSY。截止时刚租到的连接先归还再上报 BUSY。
2. **事务与截止**　租借期限与 SQL 期限独立，SQL 期限覆盖隔离设置、BEGIN、步骤、COMMIT。正常 SQL 错误在仍可用的连接上限时 ROLLBACK，保留初始错误。传输错误或 SQL 取消后由 Boost.MySQL 重置或重连。若发起 COMMIT 后收到错误，给出 UNKNOWN，有事务结果的业务层可用原键核对。连接归还和重置可能异步，因此清洁性验证在下一次租借完成之后。该设计沿用 [D04](../adr/decisions.md) 的异步池和单租约。
3. **版本账本**　专用连接的命名锁避免迁移者之间交错。使用幂等 DDL 与逐版本记账处理 DDL 已提交、账本未写的失败窗口。回归夹具先模拟这一断点再并发重试。清单比较版本和文件名，已发布文件约定保持不变。普通 SQL 事务无法包住 MySQL DDL；重试契约限定在可安全重跑的脚本。 [MySQL 8.4 原子 DDL](https://dev.mysql.com/doc/refman/8.4/en/atomic-ddl.html) · [命名锁](https://dev.mysql.com/doc/refman/8.4/en/locking-functions.html)
4. **测试边界**　M03-C 将 M02 的 Listener 与池装配在同一个单线程 io_context，使用真实回环 TCP PING。该用例验证等待数据库不会阻塞事件循环。现有服务端入口沿用 M02 的 PING 路径，BUSY 为存储层状态。

## 最小 Demo 与复现

配置启动和回归命令见 [M03 双终端手册](../testing/M03.md)。最小 Demo 执行 `timeout 15s build/debug/db_lock_demo`。两条连接锁同一行，第二条等待 250 ms 后由第一条提交放行。实际输出 `first=locked`、`second=waiting first=committing`、`second=acquired_after_commit`，退出 0。

## 实测与待验证

配置与运行见 [手册](../testing/M03.md#开发者实测)。构建使用 `cmake --preset <预设> -DRELAYIM_TEST_MYSQL=ON` 与 `cmake --build --preset <预设> --parallel 1`。四预设均构建成功。先用 `ctest --preset <预设> -L '^M03$' --no-tests=error` 跑四项，再跑全量十七项。2026-12-28 实测 Debug、Release、ASan 的两轮退出均为 0。TSan 默认 M03 0/4、退出 8，启动出现地址映射错误与崩溃。沿用 M02 的进程级 `setarch x86_64 -R` 后，M03 4/4、全量 17/17，均退出 0。

|反例或手测|真实观察|
|---|---|
|事务第二条写故意重复主键|错误 1062、回滚已确认，下一租借得到同一物理连接，隔离级和会话变量复位。|
|已写第一条后第二条锁定读取消|收到异步取消；新事务读到取消事务的写入行数为 0，访问恢复。|
|池满与停止|PONG 在 BUSY 前到达，队列溢出立即拒收，租约释放后成功复租。关池前已在等待的请求收到 unavailable。|
|迁移 SQL 故意语法错误、恢复窗口与并发|错误版本未入账，手动先执行正确 DDL 后两个迁移者并发重试，最终只记账一次。重跑零新增，旧清单访问较新的库被拒绝。|
|M03-B 开发者演练|MySQL 8.4.13。C++ 事务内 `READ-COMMITTED`。另一连接查得提交一条、回滚零条；观察会话 `READ-COMMITTED`、服务器默认 `REPEATABLE-READ`，查询退出 0。|

待验证项包括 COMMIT 响应丢失的故障注入、迁移执行期间的实例宕机，以及多 I/O 线程的数据库压力测试。迁移回归已覆盖 DDL 生效后记账前的可重跑夹具，M03-C 采用单 I/O 线程验证 PING。实际日志保存在已忽略的 `artifacts/M03/`。

状态 **REVIEW**。待本人提交 r1 候选并切换 agy。本人 M03-B、学习资料和独立评审结论待后续流程填写。
