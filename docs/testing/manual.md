# 09　本人动手验收

## 今天就能运行

下方第一组命令只需要 Python 3 标准库，在解压后的根目录执行，无需数据库。模型是可执行的规则示例，不能证明 C++ 实现、InnoDB 并发或真实 TCP 已经正确。

```bash
python3 tools/check_plan.py
python3 tools/wire.py --self-test
python3 tools/delivery_model.py
python3 -m unittest discover -s tests/plan -v
```

预期看到 12 张任务卡及链接检查成功、帧自检成功、mid 游标漏读 41、seq 顺序包含 42 和 41，以及自动测试 OK。先说出如果把游标先写、正文后写，中途进程退出会有什么后果。

## 后续模块交付的执行接口

CMake、CTest 统一按 [本机工具链](../local-toolchain.md) 使用独立版本。表中 cmake/ctest 命令均在临时 PATH 子 Shell 中执行，或使用绝对路径。

各模块使用各自的实验环境。手动动作按任务卡编号 Mxx-B 记录，使用本轮实际运行结果验收。

|引入|应提供的入口|应观察的结果|
|---|---|---|
|M00|cmake --preset debug → cmake --build --preset debug --parallel 1 → ctest --preset debug -L M00 --no-tests=error → ctest --preset debug --no-tests=error|看 BOOST_VERSION=109200、标签 3 项和全量 7 项。受限终端按手册复跑|
|[M01](M01.md)|ctest --preset debug -L M01 --no-tests=error --output-on-failure，再跑全量 CTest|标签 3 项、全量 10 项。分片 Demo 输出 2、2、3|
|[M02](M02.md)|启动 build/debug/relay-server --port 9101 --threads 4，再跑 python3 tools/wire.py --port 9101|连接分片发送两个 PING，按顺序获得两个 PONG；非法帧连接关闭|
|[M03](M03.md)|启动独立 MySQL，再运行构建预设中的 M03 CTest 与双终端 SQL 核对|确认提交一条、回滚零条、池满时 PONG 可响应及迁移可重跑|
|[M04](M04.md)|按手册启动认证节点，再运行 python3 clients/cli/main.py --port 9101 --profile alice|交互输入口令，打印节点、账号、rid 和处理结果，命令行历史无口令|
|[M05](M05.md)|在隔离库运行 dm_key_demo、M05 CTest 和 CLI 的 dm、retry、pending|二十连接同键一份，改正文冲突，提交前后断开可恢复|
|[M06](M06.md)|按手册运行 M06 CTest，乙重登执行 history、sync 20、status|离线补齐，重登不重复。周期补拉和本机提示均可触发同步|
|[M07](M07.md)|按手册运行 bash deploy/m07.sh 的 mysql、redis、A、B、status 子命令，CLI 用 --node A 或 --node B|节点回环 9101、9102，专用 MySQL healthy，私有 Redis 返回 PONG、订阅数 2。断服 30 秒检查 source=timer，恢复后检查 source=hint|
|[M08](M08.md)|在独立 M08 实验库运行 friend-request UID、friend-accept UID、friends 0 1 和 friend_observe|双方从 pending 的 out、in 变为 accepted 的 both，重复接受仍只一行|
|[M09](M09.md)|在独立 M09 实验库运行 group-create、group-join、group-send、retry 和 group_observe|发送者无副本，在线、离线各一份，加入后重试老键不补发|
|[M10](M10.md)|专用 Compose 主库、独立 Nginx stream 9100 和两节点，按手册运行 python3 -B tests/fault/run.py --case committed-before-reply|经代理重登 B 取回原 mid，Redis 离线时补齐，重启 A 和 Redis 后恢复跨节点提示|
|[M11](M11.md)|按手册准备 relayim_m11 和 Release，运行 `python3 -B bench/run.py --build "$m11_build" --scenario uniform --clients 20 --seconds 60`|先核对主库与本地集合、未完成数，再比较 STORED 与接收端提交延迟。用 matrix 复跑三轮提示与热点对照。|

## 双终端操作脚本

CLI 的交互命令是设计输入。实现时需提供 help、错误示例和清理说明。新环境先创建 alice_lab 与 bob_lab，确认服务端返回的实际 uid。用测试配置，勿复用个人密码。每次重跑新建 profile 或显式保留用于恢复的同一 profile，报告注明初始游标。

1. 终端乙连接 9102，执行 register bob_lab，再 login bob_lab，记下 uid 和 node，执行 status。终端甲通过 9101 同样创建 alice_lab。M07 以前两人都连 9101。
2. 在甲执行 dm <乙的实际uid> 你好。M05 先检查返回的 cid 与 mid 并查数据库。M06 开始在乙执行 sync 20、history，观察一条收到的消息和 seq。
3. 甲执行 retry <原cid>，用原目标原文重试。检查 mid 相同，乙再次 sync 仍仅一条。用单独的测试夹具发送同键不同正文，预期冲突，旧正文保持。
4. 关闭乙客户端，甲发三条不同 cid 再让乙用同一 profile 重登。执行 history 与 status，记录初始游标加三。重复同步不能增加行。换一个空 profile 登录乙，验证能拉到历史。
5. M08 运行 friend-request <uid>、friend-accept <uid>、friends，未获请求时尝试接受应失败。M09 运行 group-create lab、group-join <gid>、group-send <gid> hello，增加第三名成员并模拟离线。
6. 每轮保留测试时间、候选提交、脱敏客户端输出、数据库核对和失败日志。只停止项目自己的容器，保留卷，禁止用清空数据库掩盖重复记录。

## 失败定位

|看到什么|先核对|再核对|
|---|---|---|
|没有 STORED|cid 是否已存在，租约是否耗尽|提交结果未知、会话失效、回包是否被关闭路径丢弃|
|有 STORED，乙收不到|inbox 有无乙的记录、seq 与本地 after|登录代次、定时同步、PAGE 截断与本地提交。Redis 只影响速度|
|收到两次提示|两次 SYNC 后 SQLite 有几行|先区别重复提示、重复网络页与重复持久记录|
|重连后少一条|是否错误地用 mid 作游标|按 uid 查看 seq 连续性，查客户端落地是否与进度同事务|
|进程停不下来|在途操作、连接和 work guard|Redis 接收取消、数据库池状态、线程 join 顺序|

验收时先照文档操作一次，任何必须口头解释的步骤都反馈给 Codex 修改。测试写到 [模板](template.md)，评审者不能代填本人观察。
