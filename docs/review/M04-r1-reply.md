# M04 r1 开发者回复（r2 待提交）

2026-12-28，`feat/m04-auth`。`git rev-parse main` 与 r1 父提交均为 `b74f1957786079e3e7c11a7ff518eb931e6baaf7`。核对 [agy 原报告](M04-r1.md) 对应 `5f3c67d6ec444b4181bd6791d60d34d0d1a478ee`；返工起点 `d5559792d1e11152e7542f7f1bf38c816d3172b5` 仅多该报告和进度表，初始工作区干净。未修改原报告。以下为开发者证据，不是独立审核或本人验收。

## 阻断项与新增发现

- **B1**：隔离 MySQL 8.4.13 的新卷上完成建表、幂等迁移、回滚、并发同名、真实 TCP、双 PTY 与服务端日志检查。四套预设各 M04 7/7、全量 24/24，退出均 0。三项真实集成再重复 15/15。环境、账号、命令、输出与退出码见 [手册](../testing/M04.md#r2-补验)。
- **B2**：开发者重配四个原预设并审计编译参数、实际头依赖和动态链接；另在全新目录构建 ASan+UBSan 的 M04 目标，7/7。默认 TSan 映射失败仍可复现，成功结果使用进程级 `setarch x86_64 -R`。上述有效运行未报告 sanitizer 错误。CE6 所要求的审核者独立构建仍由 agy 在本人提交 r2 后完成，不能拿开发者目录代替。
- **实证缺陷：测试误判**。原 `rehearse()` 用子串核对账号，模拟注册 UID 1、登录 UID 10 时错误通过。现 [cli_test.py](../../tests/auth/cli_test.py) 精确解析唯一 UID，同时验证两次 `node=A`，补非 TTY、登录回复少一字节和服务端完整输出白名单。反例由误放行转为拒绝。未发现需改生产实现或契约的缺陷。

## 风险逐项回复

|项|r2 证据与边界|
|---|---|
|R1 / CE1|[会话测试](../../tests/auth/session_test.cpp) 在受控 CPU 队列中分别全关和 SHUT_WR，检查累计登录无增量；粘包 PING+LOGIN 顺序正确，REGISTER+LOGIN 断线不建号，最终字节和目录为零。四线程实节点另测半关与粘包后立即关闭，由退出统计和外部查询确认无误绑或新增账号。未注入 poll EINTR。|
|R2 / CE2|[MySQL 测试](../../tests/auth/mysql_test.cpp) 验证 EXPLAIN 实际 key 为 uq_users_name，真实二进制哈希回读，改动内嵌零之后的字节即登录失败；未知账号同错。四线程节点另测并发同名注册、丢 COMMIT 回包后 LOGIN 恢复同一 uid。保留读事务及现有 UNKNOWN 语义。|
|R3 / CE4|真实四线程节点，测试端接受四条数据库连接但不完成握手，8 条 LOGIN 未返回时并发 24 条 REGISTER。观察到可重试 BUSY，独立连接连续 5 次 PONG，随即发 SIGTERM。三个构建均在 12 秒内退出 0，33 条连接关闭、active=0 bytes=0。此场景模拟租借等待，不是数据库长锁或所有重置超时的上界。|
|R4 / CE5|真实双 PTY 错口令和成功路径、非 TTY、截断回复已跑。服务端 stdout/stderr 合并后只允许启动行与精确退出统计，另查两份随机输入未出现；数据库断回包实验亦限制输出格式。未输出或人工读取数据库口令，不承诺抹除所有内存副本。|
|R5 / CE3|[解析测试](../../tests/auth/parser_test.cpp) 校验解码字段、BAD_REQUEST、rid 与不断连。[会话测试](../../tests/auth/session_test.cpp) 覆盖未装配、重复 LOGIN / REGISTER、retryable 和 PONG。[MySQL 测试](../../tests/auth/mysql_test.cpp) 覆盖 find、尚未执行 post 时第 5 次租借被拒。实节点另验两类命令各四种畸形输入和重复键断连。|

## 本机受控实验

除已入库测试外，以下是本机忽略目录中的一次性探针，不进入服务器、发布构建或候选。与 CTest 串行，沿用手册终端甲的隔离环境。`build/m04-r2-observe.cpp` 用既有实验连接参数直接连 33316，按随机 name 查唯一 uid 及头行初始值。`build/m04-r2-probes.py` 启动短生命周期回环节点。CE2c 中仅转发不透明 TCP 字节，不解析 TLS；每次转发数据库响应前，独立连接先查该账号。首次可见已提交的用户及头行时丢弃该响应并关闭这条实验连接。要求 REGISTER 得到可重试 UNKNOWN，直连实验库的新节点用原凭据 LOGIN 得到观察到的 uid。CE4 使用另一个只接受连接的本机端口，不停真实库。两者均不改全局网络配置。

```bash
/usr/bin/g++ -std=c++17 -Isrc -I/opt/relay-deps/boost-1.92.0/include build/m04-r2-observe.cpp \
    -L/opt/relay-deps/boost-1.92.0/lib -lboost_charconv -lssl -lcrypto -pthread -o build/m04-r2-observe
python3 -B -u build/m04-r2-probes.py debug
python3 -B -u build/m04-r2-probes.py m04-r2-asan-ubsan
/usr/bin/setarch x86_64 -R python3 -B -u build/m04-r2-probes.py tsan
```

|构建（均退出 0）|CE2c 丢回包后找回|CE2a 并发胜者|CE4 首批观测 BUSY / SIGTERM 至退出|
|---|---|---|---|
|Debug|`m04_e109b04337da` / 28|`m04_352aab41584d` / 29|15 / 283.4 ms|
|ASan+UBSan|`m04_c378cae4272c` / 31|`m04_0a69dcc38765` / 32|2 / 304.1 ms|
|TSan -R|`m04_d4e3cc85798a` / 34|`m04_23719ba84174` / 35|4 / 283.3 ms|

首批仅统计首次可读的一组，不是总拒绝数。日志 `artifacts/M04/r2/*-ce.log`。单次实验不推导时延保证。其他工作树不会自带上述本地探针，复审可按实验步骤独立构造。未测试断电、进程崩溃和多节点。

## 可选建议

- **O1**：生产装配固定 2/8。本轮不引入通用任务异常策略；将来开放配置或接受任意任务时再一起处理构造前校验、异常传播和额度归还。
- **O2**：保留 poll 异常时拒绝绑定的行为；信号中断可能导致断链。早退分支未额外覆写，日志验证不能等同内存清零。
- **O3**：未改变只读事务的错误映射和 UID 比较。现有提交结果不明时返回可重试 UNKNOWN；更改语义需另核契约。
- **O4**：本轮不引入命令分发抽象，不跨入 M05。以上建议均非本轮确认的阻断缺陷。
