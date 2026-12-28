# 模块进度

状态依次为 READY、BUILDING、REVIEW、REWORK、VERIFY、DONE。尚未解锁填 WAIT，受阻填 BLOCKED。只允许一个活跃模块。每轮交接补基线、候选版本、报告路径与阻塞项。初始无实现提交。桌面端串行交接：Codex 记录模块基线及轮次，候选提交前不猜测其哈希；agy 报告记录实际 HEAD；审核 PASS 后由 agy 先交付技术学习与面试资料，Codex 核对后标 VERIFY。用户明确复测放行后方可 DONE（本模块分支已验收）；下一模块 READY 仅为排队，必须实际合并上一模块至 main，再从 main 创建下一分支，才能开工。分支和人工合并见 [Git 流程](../docs/07-git-workflow.md)。

|模块|状态|基线与候选|证据或阻塞|
|---|---|---|---|
|M00|DONE|基线 `d0e8df1c643a4e3ae55d1461614c6e68b32fd0c6`，r1 `506810554c2262e7a82e97b040cca39fc46945d5`|[agy r1 PASS](../docs/review/M00-r1.md) · [本人复测与放行](../docs/testing/M00.md) · [本人原答](../docs/learning/M00-personal.md) · [技术文档](../docs/learning/M00.md) · [面试资料](../docs/learning/M00-interview.md) · 2026-12-27 验收通过，M00 3/3、全量 7/7、退出 0 · 默认 TSan 运行受限 · 归档 `f34fcf1` 已集成至 `main`|
|M01|DONE|基线 `f34fcf13084fc36b3c5f975d7c60636cf360c17d`，r1 `9abb886130e47257eab695a9e718894089839665`|[开发交接](../docs/review/M01-handoff.md) · [agy r1 PASS](../docs/review/M01-r1.md) · [本人复测与放行](../docs/testing/M01.md#本人记录) · [个人笔记](../docs/learning/M01-personal.md) · [技术文档](../docs/learning/M01.md) · [面试资料](../docs/learning/M01-interview.md) · 2026-12-27 本人完成 M01-B 并明确放行 · Codex 受托复跑 M01 3/3、隔离全量 10/10，均退出 0 · 默认 TSan 运行受限 · 归档 `5fe3241` 已集成至 `main`|
|M02|DONE|基线 `5fe3241aa3ec34b295f241da2c5a612014dacc78`，r1 `d20d0e3fe7fe9c235a911e7553ce81259417c6f1`|[开发交接](../docs/review/M02-handoff.md) · [agy r1 PASS](../docs/review/M02-r1.md) · [本人复测与放行](../docs/testing/M02.md#本人记录) · [个人笔记](../docs/learning/M02-personal.md) · [技术文档](../docs/learning/M02.md) · [面试资料](../docs/learning/M02-interview.md) · 2026-12-27 本人确认 M02-B 亲测通过并明确放行 · [Codex 受托复测](../docs/testing/M02.md#codex-受托复测)四预设 M02 3/3、全量 13/13，TSan 使用进程级诊断 · 归档 `4803022` 已集成至 `main`|
|M03|DONE|基线 `4803022aa253d0df1286c9a6d94c97d39aaaccb1`，r1 `c2e0b6581dfc3befd898ae6cf238eacf9bf12aad`|[开发交接](../docs/review/M03-handoff.md) · [agy r1 PASS](../docs/review/M03-r1.md) · [本人复测与放行](../docs/testing/M03.md#本人记录) · [个人笔记](../docs/learning/M03-personal.md) · [技术文档](../docs/learning/M03.md) · [面试资料](../docs/learning/M03-interview.md) · 2026-12-28 本人确认 M03-B 并明确放行 · MySQL 8.4.13 四预设 M03 4/4、全量 17/17（TSan 使用进程级诊断） · 归档 `b74f195` 已集成至 `main`|
|M04|DONE|基线 `b74f1957786079e3e7c11a7ff518eb931e6baaf7`，r1 `5f3c67d6ec444b4181bd6791d60d34d0d1a478ee`，r2 `16e8d48aba03836cb2296ced57485c0b2195eae7`|[交接](../docs/review/M04-handoff.md) · [agy r1 BLOCKED](../docs/review/M04-r1.md) · [r1 回复](../docs/review/M04-r1-reply.md) · [agy r2 PASS](../docs/review/M04-r2.md) · [技术文档](../docs/learning/M04.md) · [面试资料](../docs/learning/M04-interview.md) · [个人学习确认](../docs/learning/M04-personal.md) · [Codex 受托复测](../docs/testing/M04.md#codex-受托复测)：MySQL 8.4.13 双终端与 SQL 核对通过，Debug M04 7/7、全量 24/24。2026-12-28 [本人确认并放行](../docs/testing/M04.md#本人记录)，归档 `7dd1660` 已集成至 `main`。|
|M05|DONE|基线 `7dd1660db5e9ac0ef7b4ab0696e981e53bf5afe0`，r1 `d8b5a77ca090bb99381461518503d194a492e408`|[开发交接](../docs/review/M05-handoff.md) · [agy r1 PASS](../docs/review/M05-r1.md) · [技术文档](../docs/learning/M05.md) · [面试资料](../docs/learning/M05-interview.md) · [个人记录](../docs/learning/M05-personal.md) · [Codex 受托复测](../docs/testing/M05.md#codex-受托复测) A、B、C 通过，Debug 模块 7/7、全量 31/31。默认 TSan 映射受限，进程级 -R 通过。2026-12-28 [本人确认并放行](../docs/testing/M05.md#本人记录)，归档 `3b95bc4` 已集成至 `main`。|
|M06|REVIEW|基线 `3b95bc4affd66a2a2b85d4e1cc2093171ebdf6ec`，r1 待本人提交|[开发交接](../docs/review/M06-handoff.md) · [手测与证据](../docs/testing/M06.md) · M06 三项通过，Debug、ASan、进程级 -R 的 TSan 全量 34/34，Release 33/33。默认 TSan 映射受限。待本人提交候选后切换 agy。|
|M07|WAIT|—|—|
|M08|WAIT|—|—|
|M09|WAIT|—|—|
|M10|WAIT|—|—|
|M11|WAIT|—|—|
