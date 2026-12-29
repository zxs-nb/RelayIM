# M08 r1 返修答复

分支 `feat/m08-friends`，模块起始基线 `061abdcff0924728201064dd475682ba1ad9a108`。已核对 [agy 原报告](M08-r1.md) 对应的 r1 候选 `c5e6909411ee88c3c77aa55993fc7fb798110d14`（唯一父提交为上述基线，裁决 `CHANGES`）。`docs/review/M08-r1.md` 原文保留未改。本轮 `r2` 候选待本人检查并本地提交后交 agy 复审。

> 接手说明：Codex 在中断前已将 `tracking/status.md` 切换为 `REWORK`，在 `CMakeLists.txt`、`tests/db/db_tests.cpp`、`tests/friends/observe.cpp`、`tests/friends/tcp_test.py` 补入了首版 `D1` 失败断言并保存了 `artifacts/M08/r2/red3.log`，尚未修改 `src/storage/transaction.cpp`。本次在其基础上补齐 `isolation`/`COMMIT`/`ROLLBACK` 延迟 OK 包回归、`O1`/`O2` 与 `check_plan.py` 修复，完成全部四套预设验证与文档交接。

## D1（P1 / 阻断）· 已复现并修复，待复审

### 1. 复现（Red）与修复后（Green）对照

先保持 `src/storage/transaction.cpp` 未修复，补强 `tests/friends/observe.cpp`（轮询等待阻塞的 `INSERT INTO friendships%`）、`tests/db/db_tests.cpp`（保留 `locked_dml` 并新增 `DelayProxy` 覆及 `isolation`/`COMMIT`/`ROLLBACK` 延迟 OK 包）及 `tests/friends/tcp_test.py`（`recovery` 六路探针）。修复前后实测（Debug，日志见忽略目录 `artifacts/M08/r2/`）：

|用例|修复前（Red，未改 `transaction.cpp`）|修复后（Green）|
|---|---|---|
|`db_transaction`|退出 `8`：`db test: late DML OK displaced SELECT result`（未及进入后续 `DelayProxy` 检查）|退出 `0`：`locked_dml=cancelled connection=2406->2407`、`delayed_ok_recovery=isolation,commit,rollback`|
|`friend_recovery`|退出 `8`：`ODKU TEMPORARY=4.00s connection=1093 remaining=['1093']`；6 项探针全败：`FRIEND_LIST` 空页 `rows=0`、`FRIEND_ACCEPT` `ERROR NOT_FOUND`、`FRIEND_REQUEST` `ERROR NOT_FOUND`、`SYNC` 空页 `rows=0`、`LOGIN` `ERROR AUTH_FAILED`、`SEND_DM` 错乱|退出 `0`：`ODKU TEMPORARY=4.20s connection=1268 remaining=['1273', '1269']`（全量复跑 `1453 -> ['1458']` / `2575 -> ['2580']`），6 项探针全部返回真实结果，原连接已下线重建|

### 2. 根因与最小修复

在 [src/storage/transaction.cpp](../../src/storage/transaction.cpp) 中修改 `Transaction::fail()` 并新增 `Transaction::close_and_finish()`：

1. **优先拦截 `!can_rollback`（置于 `if (!active_)` 之前）**：无论发生在 `isolation`、`begin`、`statement` 还是 `commit` 阶段，只要 `mysql::is_fatal_error(ec)` 为真（包含 `asio::cancel_at` 引发的 `operation_aborted`），一律先调用 `close_and_finish()` 主动关闭连接，避免迟到的 OK 包被池中后续 `COM_RESET_CONNECTION` 误吞导致永久 `+1` 协议包错位。
2. **`!active_` 仅在可回滚/非致命错误下直接 `finish()`**：确保 `SET SESSION` / `START TRANSACTION` 超时或传输错误不会带着脏 socket 返回 `idle_list`。
3. **`ROLLBACK` 回调致命失败同样断连**：当 `ROLLBACK` 自身触发 `2s` 超时或致命传输/协议错误（`mysql::is_fatal_error(rollback_ec)`）时，同样转入 `close_and_finish()`，避免把未确认且可能残留迟到包的工作连接归还池内。
4. **TLS 下短限时关闭（Boost.MySQL `1.92.0` 核实）**：实验库启用 `ssl_mode::require`。核对本机 Boost `1.92.0` 源码：
   - `quit_connection.hpp` 在发出 `COM_QUIT` 前已同步将 `st.status` 置为 `connection_status::not_connected`；
   - 若服务端仍阻塞在 InnoDB 行锁上，无超时的 `async_close()` 会卡在 `async_ssl_shutdown()` 等待 `close_notify`（最长可达 `50s`）；
   - `close_and_finish()` 使用 `lease_->async_close(asio::cancel_after(std::chrono::milliseconds(200), [self = shared_from_this()](mysql::error_code) { self->finish(); }))` 后，超时取消 `ssl_shutdown` 时 `close_connection.hpp` 与 `engine_impl.hpp` 仍执行 `next_action::close()` 同步关闭底层 TCP 套接字；
   - `finish()` 释放 `lease_ = {}` 后，`connection_node` 进入 `reset_in_progress`，`run_pipeline.hpp` 立即以 `not_connected` 失败并转入 `connect_in_progress` 重建新 `CONNECTION_ID()`。实测 `friend_recovery` 的 `ODKU TEMPORARY=4.20s` 恰好与 `4.00s` SQL 超时 + `200ms` 关闭上限吻合。

## 其余审核意见逐条回复

|编号|状态与处理|说明与证据|
|---|---|---|
|R1|保留记录|默认 ASLR 下 `ctest --preset tsan -L '^M08$'` 仍为 `1/7`、退出 `8`（仅纯 Python `friend_pair_demo` 通过，其余 6 项启动期报 `FATAL: ThreadSanitizer: unexpected memory mapping`，0 条 data race）。进程级 `/usr/bin/setarch x86_64 -R` 下 `M08` `7/7`、全量 `47/47` 均退出 `0`，0 条 data race。未改系统 ASLR。|
|R2|保留设计并说明取舍|原申请人越权 `FRIEND_ACCEPT` 继续走“锁行 -> 0 行条件 `UPDATE` -> `COMMIT` -> 返回 `FORBIDDEN`”。原因：`contracts/storage.md` 明确要求“按锁定的原状态和影响行数区分本人越权、首次通过与接收方重试”；且 `Transaction::finish()` 规定 `results` 仅在 `COMMIT` 确认后交付，若在 `Statement::require` 提前中止会清空 `results`，必须通过额外可变侧信道才能区分 `NOT_FOUND` 与 `FORBIDDEN`，反而破坏 M03 `Transaction` 抽象。该路径不改动任何数据行；若恰在 0 行 `COMMIT` 断连返回 `UNKNOWN`，客户端重试会收敛为 `FORBIDDEN`。|
|R3|确认范围边界|本轮未引入针对好友写入的 `COMMIT` 回包丢失故障框架（M10）、MySQL 崩溃重启或高并发压测（M11），但已在 M03 存储层 `db_transaction` 补齐 `isolation`/`COMMIT`/`ROLLBACK` 延迟 OK 包的断连重连验证。M08-B 用户本人手测待 `r2` 复审 `PASS` 后开展。|
|O1|已采纳（最小防御加固）|在 [src/friends/friend_service.cpp](../../src/friends/friend_service.cpp) 新增 `valid_state()`，于 `page()` 与 `response()` 显式校验 `tx.results` 非空/长度、每行 `row.size()` 与字段类型（`is_int64`/`is_string`）、`state` 严格属于 `{"pending","accepted"}`、`requested_by` 属于 `{uid, peer}`，以及 `Action::accept` 的 `affected_rows()` 与原状态严格匹配（`pending -> 1`，`accepted -> 0`）。|
|O2|已采纳（补入自动化回归）|1) [CMakeLists.txt](../../CMakeLists.txt) 将 `friend_schema` 链接 `relayim_friends` 与 `Boost::json`，在 [tests/friends/schema.cpp](../../tests/friends/schema.cpp) 的隔离库 `relayim_m03_migrations_test` 补齐显式跨位数数值 `uid` 排序（`2,7,9,11,15,20` 围绕 `self=10`）、游标跨本人（`after=7/9/10`）、尾页与 `INT64_MAX` 空页及队满 `BUSY` 回归；2) 在 [tests/friends/tcp_test.py](../../tests/friends/tcp_test.py) `race()` 补入 10 轮 `FRIEND_REQUEST` vs `FRIEND_ACCEPT` + 4 路 `pending` 并发交错（全量实测 Debug 与 ASan 均观察到 `not_found=9 accepted=1` 两种合法交错，`requester_forbidden=10/10`）。|

## 主动延伸自查记录

1. **存储与事务层（`src/storage/transaction.cpp`、`src/storage/mysql_runtime.cpp`）**：
   - 全仓检索 `async_acquire`/`pooled_connection`/`async_transaction`/`return_without_reset`，确认全部 6 个生产调用点均经由 `async_transaction`，无绕过封装直借租约或跳过 reset 的路径。
   - `MySqlRuntime::State` 将 `pool_ex_` 与 `conn_ex_` 绑定到同一 `strand`，`cancel_at`/`cancel_after` 定时器与池内部连接任务无跨线程竞态；`MySqlRuntime::stop()` 仅取消池与待借请求，在途租约持有者通过 `shared_ptr<pool_impl>` 安全完成并归还（`async_close` 上限 `200ms`，`ROLLBACK` 上限 `2s`），无挂起不退出隐患。
   - `Transaction::advance()` 仅在 `TxPhase::commit` 失败时标记 `DbStatus::unknown`；`COMMIT` 发出前超时保持 `DbStatus::failed`；`FriendService::response()` 仅在 `tx.check_failed && tx.rollback_confirmed` 时返回 `NOT_FOUND`，不会把回滚失败误判为不存在或把未提交误报为成功。
2. **协议、会话共享路径与 CLI（`src/net/session.cpp`、`src/protocol/command_parser.cpp`、`clients/cli/friends.py`）**：
   - `Session::authenticated_request` 在跨线程 `post` 前完成帧编码与会话+节点双层字节预留，失败由 `Frame` 析构 RAII 归还，回到 `strand` 后再次检查弱引用、`state_`、`gate_` 与 `uid_`。
   - `CommandParser` 通过 `UniqueKeys` 与精确字段个数白名单阻止重复键（含转义）与身份注入。
   - `clients/cli/friends.py` 经 `Inbox.read_reply` 保留异步 `CHANGED` 提示（`dirty=True`），严格校验 `rid`、`v`、`retryable`、`FRIENDS` 字段与游标单调性，不修改 SQLite 的 `pending`/`received`/`progress`。
   - 核查 M00–M08 未发现需扩大至 M09 的缺陷，未修改协议 v1、`000..005` 迁移或既有认证/消息/Redis 实现。
3. **回归检查器误报修复（`tools/check_plan.py`、`tests/plan/test_spec.py`）**：
   - 全量回归时发现 `check_plan` 失败：`/home/zxs/桌面/RelayIM/docs/review/M08-r1.md missing mysql::error_code`。原因是 [tools/check_plan.py](../../tools/check_plan.py) 原正则直接扫描原始 Markdown 文本，将 `M08-r1.md` 行内代码 `` `[self = shared_from_this()](mysql::error_code)` `` 误判为相对文件链接。
   - 在不动 `docs/review/M08-r1.md` 原文的前提下，为 `tools/check_plan.py` 提取 `markdown_links()`，跳过围栏代码块与行内反引号（同时保留 `` [`label`](path) `` 这类真实链接校验），并在 [tests/plan/test_spec.py](../../tests/plan/test_spec.py) 增补 `PlanCheck` 两项单测。修复后 `check_plan.py` 与 13 项 `tests/plan` 全部通过。

## 验证摘要

- 四套预设均在专用 `relayim_m08`（`127.0.0.1:33338`）以 `--parallel 1` 串行执行，先 M08 再全量，随后完成 `compile_commands.json` 与 `relay-server` 二进制检查（`debug`/`asan`/`tsan` 各 42 TUs、`release` 40 TUs，全部 `-std=c++17`、`0` `-std=gnu++`、`0` 系统 Boost 路径、`0` `RELAYIM_TEST_CID`/`RELAYIM_TEST_PHASE` 标记）。
- 完整命令、时长、样本与清理状态见[测试手册 r2 返修实测](../testing/M08.md#r2-返修实测)和[第 2 轮交接](M08-handoff.md)。专用 MySQL 已停止为 `Exited (0)`，数据卷与 `build/m08-lab/` 保留。
- 剩余边界：本人 `M08-B` 双终端复测与验收待 `r2` 复审 `PASS` 后进行。
