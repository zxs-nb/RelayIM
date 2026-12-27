# 当前模块验收后：只读合并检查和用户操作指导

读取 AGENTS.md、docs/05-workflow.md、docs/07-git-workflow.md、tracking/status.md、当前模块最新独立 PASS 审核报告、两份审核后学习资料以及本人实际验收记录。绝不替用户执行 Git 写操作。

检查当前分支是否符合约定、工作区是否干净、实际 HEAD 和 main 的完整哈希、main 是否为 HEAD 祖先、候选哈希是否为 HEAD 祖先，逐项核对 main..HEAD 的提交和完整差异，以及 PASS 候选到当前 HEAD 的差异是否仅为允许的归档。需要复审的改动、本人未确认、学习资料缺失、主线分叉、未提交改动时报告尚不能合并及解决条件。不要自动修复冲突或变更历史。

在全部核对通过时列出当前模块、PASS 候选、待合并 HEAD、main、报告和验收路径及 FF_READY，解释具体差异与限制，等待本人确认。由用户本人执行 docs/07-git-workflow.md 对应的 git switch main、git merge --ff-only 实际分支、合并后核对及创建下一模块分支的命令。逐步给命令并核对输出；前置状态变化或失败时停止。不要自动删除旧分支、推送或启动下一模块。
