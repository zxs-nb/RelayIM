# 模块进度

状态依次为 READY、BUILDING、REVIEW、REWORK、VERIFY、DONE。尚未解锁填 WAIT，受阻填 BLOCKED。只允许一个活跃模块。每轮交接补基线、候选版本、报告路径与阻塞项。初始无实现提交。桌面端串行交接：Codex 记录模块基线及轮次，候选提交前不猜测其哈希；agy 报告记录实际 HEAD；审核 PASS 后由 agy 先交付技术学习与面试资料，Codex 核对后标 VERIFY。用户明确复测放行后方可 DONE（本模块分支已验收）；下一模块 READY 仅为排队，必须实际合并上一模块至 main，再从 main 创建下一分支，才能开工。分支和人工合并见 [Git 流程](../docs/07-git-workflow.md)。

|模块|状态|基线与候选|证据或阻塞|
|---|---|---|---|
|M00|REVIEW|基线 `d0e8df1c643a4e3ae55d1461614c6e68b32fd0c6`，r1 候选待用户提交|[交接](../docs/review/M00-handoff.md) · [实测](../docs/testing/M00.md) · TSan 运行受阻，待 agy 审核 `docs/review/M00-r1.md`|
|M01|WAIT|—|—|
|M02|WAIT|—|—|
|M03|WAIT|—|—|
|M04|WAIT|—|—|
|M05|WAIT|—|—|
|M06|WAIT|—|—|
|M07|WAIT|—|—|
|M08|WAIT|—|—|
|M09|WAIT|—|—|
|M10|WAIT|—|—|
|M11|WAIT|—|—|
