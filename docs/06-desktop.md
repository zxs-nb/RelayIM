# 桌面端远程协作指南

## 一次性连接

沿用已有的 Windows 桌面端与 Ubuntu SSH 连接。当前已知工程为 Ubuntu 上的 /home/zxs/桌面/RelayIM。确认新旧项目是独立目录。不要新建 SSH 密钥、重配主机连接、重装 CLI 或调整代理。连接故障先检查当前桌面会话能否运行只读命令，再针对具体错误处理。

1. 在 Codex 桌面端使用已配置的 Ubuntu 远程主机，添加或打开该远程项目目录。选择现有工作目录进行开发，避免云环境、Windows 本地同名目录或独立工作树混淆。
2. 在 Antigravity 桌面端使用同一 SSH 主机连接。若使用新版独立应用，在 SSH 窗口的 Projects 中创建项目并浏览远程目录，选同一项目的现有工作目录（Local 模式是相对于 SSH 主机）。打开新会话。不要同时启动两边的修改任务。
3. Codex 从项目根读取 AGENTS.md。Antigravity 支持项目根 AGENTS.md 与 .agents/rules/ 文件，项目专属审核规则已放入 .agents/rules/relayim-review.md。旧版本若未自动加载，显式让它读取这两个文件。规则仅约束本项目，不改全局设置。
4. 两边分别发送「读取 prompts/preflight.md 并执行，只做只读检查」。分别核对 PROJECT_ROOT、BRANCH、HEAD 与 M00 READY，确认实际工具在 Ubuntu 执行。两边 HEAD 应与 Ubuntu 终端最新 Git 提交一致。不要要求打印代理值，变量存在性只作诊断。
5. 两边均通过后，Codex 新会话发送「读取 prompts/start.md，启动 M00」。agy 保持空闲，待候选提交后再审核。

官方说明供核对：[Codex 项目指令](https://developers.openai.com/cookbook/examples/codex/codex_prompting_guide)、[Antigravity 连接 SSH](https://antigravity.google/docs/ssh/)、[Antigravity 规则](https://antigravity.google/docs/rules/)。界面随版本变化，应以实际连接及只读预检为准。

## 日常启动指令

|发送给|何时|一句话指令|
|---|---|---|
|Codex|首次实现|读取 prompts/start.md，开始 M00。|
|Codex|上一模块已合并且新分支 READY|读取 prompts/implement.md，实施当前 READY 模块。|
|agy|用户提交候选后|读取 prompts/review.md，审核当前 REVIEW 候选。|
|Codex|agy 输出 CHANGES|读取 prompts/fix.md，按本轮报告修复。|
|agy|独立审核 PASS 后|读取 prompts/knowledge.md，完成本模块技术学习文档、关系和流程图、八股和面试资料（review.md 内已安排）。|
|Codex|agy 学习资料交付完毕|核实最终审核与学习资料版本，按 docs/05-workflow.md 准备本人复测，更新为 VERIFY。|
|任一学习助手|本人学习|读取 prompts/learn.md，按当前模块逐题训练。|
|Codex|本人真实测试通过，明确验收|读取 prompts/accept.md，并依据我的实际反馈归档。|
|架构或协作助手|本人提交验收归档后|读取 prompts/merge.md，做只读核对，等待本人确认并指导我手动合并 main。|

每次切换都在相应桌面端发送一句话，不需要搬运完整提示词或报告。具体 Git 快照、报告命名、裁决和人工验收见 [交接流程](05-workflow.md)，每模块分支与手动合并步骤见 [Git 流程](07-git-workflow.md)，学习资料见 [知识库规范](learning/guide.md)。Python 仍可用于协议测试、数据模型、客户端和压测，不用于驱动两个 AI。

## 权限与故障

应用保留原有权限与沙箱。Codex 只在本项目编写，agy 在审核阶段只写本轮 docs/review/ 报告，在 PASS 后只写该模块正式学习资料和知识索引。若不能安全授权，可在聊天返回资料由用户保存。两者的项目规则是行为约定，不是操作系统强制只读限制。若希望进一步隔离审核，可按交接流程使用单独工作树。

若桌面连接异常，先分别确认主机、项目路径、登录状态与终端环境。不要因工具缺少权限就关闭所有权限保护，也不要让 AI 修改全局配置。代理变量不存在时，记录是哪个应用的终端缺失及模型实际能否正常响应，再决定是否排障。
