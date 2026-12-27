# 每模块一分支，人工确认合并

## 分支原则

main 保存已验收并集成的稳定版本。每个模块使用一个从最新 main 创建的独立 feat 分支，开发、返工、审核记录、最终学习资料及验收归档都在该分支提交。使用 Git 本地候选提交固定审核范围，保留所有真实历史；不自动推送，不需要新增远程仓库。

当前 M00 已有 feat/m00-toolchain，继续使用，不重复创建或提前合并。该分支含初始化后的桌面端规则更新。正式实现前记录实际 HEAD 为本模块的实现基线，最终合并前仍检查 main 到验收归档 HEAD 的完整差异（包含规则更新）。以后模块从上一模块合并完成后的 main 创建。

|模块|约定分支|
|---|---|
|M00|feat/m00-toolchain|
|M01|feat/m01-protocol|
|M02|feat/m02-network|
|M03|feat/m03-database|
|M04|feat/m04-auth|
|M05|feat/m05-direct-message|
|M06|feat/m06-sync-recovery|
|M07|feat/m07-cluster|
|M08|feat/m08-friends|
|M09|feat/m09-groups|
|M10|feat/m10-fault-deploy|
|M11|feat/m11-performance|

## 何时可以准备合并

1. 当前模块及既有回归通过，agy 最新审核报告 PASS，且记录真实候选完整哈希。
2. agy 已完成与 PASS 候选对应的技术学习和面试资料。用户已实际复测、了解本模块并明确认可验收。若本人复测失败，回到本模块修复和审核，不能合并。
3. Codex 按归档指令整理本人反馈、审核和知识库链接、tracking/status.md。用户检查并手动提交归档。归档之后若代码、测试、编译配置或契约改变，必须重新送审和复测。只允许经过检查的非功能性归档差异沿用原审核。
4. DONE 表示该分支的模块已获本人验收，下一模块 READY 表示可以排队准备。只有当前模块真正集成进 main 且用户从更新后的 main 创建对应下一模块分支，才允许下一模块开工。未合并时不能在本模块分支继续开发下一模块。保留已验收的分支，便于追溯和核对。
5. 用户单独确认本次合并。AI 只提供只读检查、差异说明和逐条执行指导，不执行 git switch、merge、rebase、cherry-pick、push 或创建/删除分支。两个桌面端在切换分支、合并期间均停止执行任务。

## 合并前的只读核对

在 Ubuntu 项目根执行，示例为 M00：

```bash
git status --short --branch
git branch --show-current
git rev-parse HEAD
git rev-parse main
git log --oneline main..HEAD
git diff --stat main HEAD
git diff --check main HEAD
git merge-base --is-ancestor main HEAD && echo FF_READY
```

核对当前分支为约定分支、所有改动已提交、main 是当前 HEAD 的祖先、`FF_READY` 出现。使用审核报告中的真实完整候选哈希检查候选可追溯性及候选之后的全部差异。确认学习资料引用同一候选，真实本人验收记录齐全。旧审核、未完成模块、无关改动、敏感文件、未知差异或 main 分叉时先解释与处理，不能用强制合并跳过检查。

向架构/协作助手提供上述输出及最终报告路径。也可在桌面端发送「读取 prompts/merge.md，只读核对当前模块并给出合并指导，不执行 Git 写操作」。由用户判断是否同意，实际命令须根据当前分支和哈希生成。不要默认执行下文示例。

## 用户确认后手动合并

以下是 M00 的示例，仅在前置检查通过、本人明确同意并且候选及工作区保持不变时执行。先切换至 main 并检查分支：

```bash
git switch main
git status --short --branch
```

然后进行仅快进合并：

```bash
git merge --ff-only feat/m00-toolchain
```

核对结果：

```bash
git status --short --branch
git rev-parse main
git rev-parse feat/m00-toolchain
git log --oneline -5
```

两个完整哈希应一致，工作区干净，进度表已归档。快进合并保留原有提交，不产生额外 merge commit。若任何一步失败或 main 存在分叉，停止，保留现场并报告具体原因，不自动重写历史或清理文件。

下一模块确实 READY 时，用户从当前 main 创建新分支：

```bash
git switch -c feat/m01-protocol
git status --short --branch
git rev-parse HEAD
git rev-parse main
```

两端确认新分支和同一 HEAD 后再开发。若分支已存在，先检查其历史，不强制覆盖。M11 完成时无需创建后续分支。整个过程中无需改变 SSH、代理、登录和全局 Git 配置。
