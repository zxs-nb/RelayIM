# RelayIM · 用 Boost 构建可靠消息服务

**自动协作版 1.1 · 2026-12-26 · 尚未开始 M00。** 这是新仓库的设计与协作包。服务端、部署和压测留给后续模块实现。现有可运行内容是自动协作控制器、独立协议探针、可靠性参考模型和文档检查器。所有用例均为验收要求，结果以各模块实测报告为准。

**首次使用请先看 [自动协作指南](docs/06-automation.md)**。已配置完成后，启动一轮只需 python3 tools/relay.py run。

## 先把问题讲清楚

A 给 B 发消息。A 所在的节点提交了事务，来不及回包就退出。A 换节点重发，B 此时还断了 Redis 通知。系统怎样让 A 查回同一个结果，B 恢复后只显示一条？这就是首个值得录屏的场景。

目标是面向 Linux C++ 后端实习的原创项目。用同一个 C++17 可执行文件启动多个节点，Boost.Asio 管理长连接，Boost.MySQL 写入消息和收件箱，Boost.Redis 加速通知，Boost.JSON 定义协议。客户端只要能演示并验证投递。使用全新的服务端代码，不依赖其他网络框架。

## 十分钟启动

1. 将压缩包解到独立目录，在 Ubuntu 的 RelayIM 根目录工作。保留原有项目。若目录尚未纳入 Git，先确认上层也没有其他仓库，再执行下方初始化命令。
2. 先读 [选题](docs/01-choice.md)、[架构](docs/02-architecture.md)、[可靠性](docs/03-delivery.md)。用参考模型跑一次“重试后只显示一次”。
3. 初始化后运行 python3 tools/relay.py doctor 检查环境，再执行 python3 tools/relay.py run。控制器按当前任务卡调用两个 CLI。
4. 按 [联调手册](docs/testing/manual.md) 与当前任务卡复测。收到评审、本人复测和口述记录后再进入下一个模块。控制器在 VERIFY 停下，复测后用 accept 记录结果。

```bash
python3 tools/check_plan.py
python3 -m unittest discover -s tests/plan -v
python3 tools/delivery_model.py
python3 tools/wire.py --self-test
```

仅在新的独立目录执行一次，加入前先用 git status 检查文件范围。

```bash
git init -b main
git add README.md AGENTS.md .gitignore contracts docs examples prompts tests tools tracking
git diff --cached --stat
git commit -m "docs: define RelayIM design and acceptance workflow"
git switch -c feat/m00-toolchain
```

## 阅读地图

|想解决的问题|位置|
|---|---|
|为什么选择这个题目，怎样借鉴开源项目|[候选比较](docs/01-choice.md) · [资料与代码位置](docs/sources.md)|
|对象归谁管、线程怎样协作|[组件与生命周期](docs/02-architecture.md) · [决策记录](docs/adr/decisions.md)|
|为什么不会跳消息，重复请求如何判定|[可靠性推演](docs/03-delivery.md) · [数据模型](contracts/storage.md)|
|客户端怎么调，怎样升级协议|[协议 v1](contracts/protocol.md) · [示例帧](examples/frames.jsonl)|
|本周做什么、谁先动手|[里程碑](docs/04-roadmap.md) · [工作约定](AGENTS.md) · [交接流程](docs/05-workflow.md)|
|如何自己验收、复现宕机和做对照实验|[手测](docs/testing/manual.md) · [故障与性能](docs/testing/lab.md)|
|如何理解代码、记录个人贡献|[知识库](docs/learning/index.md) · [示范笔记](docs/learning/example.md)|
|第一项工作|[M00 任务卡](docs/modules/M00.md) · [进度](tracking/status.md)|

## 第一版边界

小群最多 32 人，消息只含文本，按收件人排序。历史保留至测试环境清理，容量受测试预算限制。允许同账号多连接，各客户端有自己的本地进度。暂不承诺多机房容灾、全局消息顺序、已读回执、永久无限容量或业务端到端恰好执行一次。默认仅在隔离的本机实验环境使用测试账号。
