# 后续模块发给 Codex

读取 AGENTS.md、docs/05-workflow.md、docs/local-toolchain.md 与 tracking/status.md，定位唯一已解锁的 READY 模块。按 docs/07-git-workflow.md 核对上一模块本人验收、归档及其保留分支已合并入 main（git merge-base --is-ancestor 上一分支 main）。要求当前模块正确的新分支从最新 main 创建、开工时 HEAD 与 main 一致；不符合先说明，由用户完成分支操作。检查通过后读取对应任务卡、契约、决策和最近交接。记录当前实际 HEAD 为模块起始基线，标 BUILDING。用五行概括交付行为、涉及类、不变量、排除项和失败用例。先给一个可独立编写的最小 API Demo 和预期现象，再在模块边界内实现。

先定义失败用例，再实现逻辑和错误路径。运行本模块、旧回归和相关 sanitizer 或隔离集成实验，记录实际证据。补齐真实命令的手测文档、开发事实与评审交接。正式技术学习文档、关系图和面试资料由 agy 最终 PASS 后整理。跨模块设计变化说明影响和候选方案。记录 REVIEW 状态和轮次，候选哈希待用户提交，停止等 agy。不要跨模块、改动全局环境、自动提交推送或宣称本人已验收。
