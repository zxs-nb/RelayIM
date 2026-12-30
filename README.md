# RelayIM · 用 Boost 构建可靠消息服务

**桌面端协作版 1.3 · [模块进度](tracking/status.md)**。从 [M00 手测手册](docs/testing/M00.md) 构建离线依赖探针，工具版本和缓存处理见 [构建说明](docs/toolchain.md)。全量回归也会运行协议自检、可靠性参考模型和文档检查器。

## 重建与双节点实验

在 Ubuntu 工程根目录准备[本机工具链](docs/local-toolchain.md)、Docker Compose 和本地 `mysql:8.4` 镜像、Redis 服务端与命令行。按 [M11-B](docs/testing/M11.md#m11-b-重建与双节点实验) 从空构建目录生成 Release，启动项目专用主库并迁移。小规模实验自动启动两个回环节点，发送端登录 A，接收端登录 B。逐条核对发送键、主库收件箱和接收端 SQLite 后，再读两类延迟和对照结果。

标准 CLI、双节点代理、故障回放、停机与回退见 [M10 部署手册](docs/testing/M10.md)。M10 的故障用例会停启其专用主库，请按手册分开运行两个实验环境。

**首次使用请先看 [桌面端协作指南](docs/06-desktop.md) 与 [本机工具链](docs/local-toolchain.md)**。当前不启用旧自动调度。

## 先把问题讲清楚

A 给 B 发消息。A 所在的节点提交了事务，来不及回包就退出。A 换节点重发，B 此时还断了 Redis 通知。系统怎样让 A 查回同一个结果，B 恢复后只显示一条？这就是首个值得录屏的场景。

目标是面向 Linux C++ 后端实习的原创项目。用同一个 C++17 可执行文件启动多个节点，Boost.Asio 管理长连接，Boost.MySQL 写入消息和收件箱，Boost.Redis 加速通知，Boost.JSON 定义协议。客户端只要能演示并验证投递。使用全新的服务端代码，不依赖其他网络框架。

## 开发入口

1. 两个桌面端使用已有 SSH 连接打开 Ubuntu 的 /home/zxs/桌面/RelayIM 项目。新 Git 基线已由用户建立，无须重复初始化。
2. 分别读取 [预检提示](prompts/preflight.md)，核对真实路径、当前分支、HEAD、M00 状态、独立工具链及项目角色规则。
3. Codex 从 [首次任务](prompts/start.md) 开始，仅交付 M00。实现、测试和文档齐全后停止，由用户提交候选。agy 在同目录串行执行 [审核提示](prompts/review.md)，输出独立审核报告并在 PASS 后按 [知识库规范](docs/learning/guide.md) 整理面向用户的技术和面试资料。返工时读取 [修复提示](prompts/fix.md)。
4. 按 [联调手册](docs/testing/manual.md) 与当前任务卡亲自复测，学习、复述并明确放行。最终验收后提交资料，按 [Git 流程](docs/07-git-workflow.md) 由用户确认后手动合并回 main，再从最新 main 创建下一模块分支。

协议参考模型及文档检查为普通辅助测试，可以按需执行，不会调用两个 AI：

```bash
python3 tools/check_plan.py
python3 -m unittest discover -s tests/plan -v
python3 tools/delivery_model.py
python3 tools/wire.py --self-test
```

## 阅读地图

|想解决的问题|位置|
|---|---|
|为什么选择这个题目，怎样借鉴开源项目|[候选比较](docs/01-choice.md) · [资料与代码位置](docs/sources.md)|
|对象归谁管、线程怎样协作|[组件与生命周期](docs/02-architecture.md) · [决策记录](docs/adr/decisions.md)|
|为什么不会跳消息，重复请求如何判定|[可靠性推演](docs/03-delivery.md) · [数据模型](contracts/storage.md)|
|客户端怎么调，怎样升级协议|[协议 v1](contracts/protocol.md) · [示例帧](examples/frames.jsonl)|
|本周做什么、谁先动手|[里程碑](docs/04-roadmap.md) · [工作约定](AGENTS.md) · [交接流程](docs/05-workflow.md) · [分支与人工合并](docs/07-git-workflow.md)|
|如何自己验收、复现宕机和做对照实验|[手测](docs/testing/manual.md) · [故障与性能](docs/testing/lab.md)|
|如何理解代码、记录个人贡献|[知识库](docs/learning/index.md) · [示范笔记](docs/learning/example.md)|
|第一项工作|[M00 任务卡](docs/modules/M00.md) · [进度](tracking/status.md)|

## 第一版边界

小群最多 32 人，消息只含文本，按收件人排序。历史保留至测试环境清理，容量受测试预算限制。允许同账号多连接，各客户端有自己的本地进度。暂不承诺多机房容灾、全局消息顺序、已读回执、永久无限容量或业务端到端恰好执行一次。默认仅在隔离的本机实验环境使用测试账号。
