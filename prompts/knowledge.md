# 发给 agy：审核通过后的知识库交付

先读取 AGENTS.md、.agents/rules/relayim-review.md、docs/learning/guide.md、docs/learning/template.md、docs/learning/interview-template.md、当前模块交接和本轮原始审核报告。仅在最后一轮独立审核为 PASS 且候选完整哈希等于当前 HEAD、所有代码和测试保持一致时执行。若 Git 已变化，核查实际差异，报告是否需重审，不凭旧结论继续。CHANGES 或 BLOCKED 停止本任务。

根据真实候选独立整理 docs/learning/Mxx.md、docs/learning/Mxx-interview.md，更新 docs/learning/index.md 的实际链接。两份文档的候选、审核报告、实测范围一致；按模板提供技术讲解、源码地图、真实对象/模块依赖、Mermaid 关系与流程图、设计选择、不变量、API、陷阱与审核复盘，以及八股、参考回答、深入追问、手写题和复习速记。若资料源于前一轮，按新 PASS 候选全面复核并更新，不覆盖原始审核报告。把图与实际代码和真实测试一一对应，每份文档写清限制；不虚构类、功能、性能、测试或本人贡献。

本任务仅允许写上述学习资料及索引，不修改进度、实现、构建、测试、契约或 Git 状态，不代替本人验收。最终返回文件路径、学习顺序、重点知识和一条待本人回答的问题；结束本轮并等待用户实际测试。若写文件权限不足，输出完整 Markdown 供用户保存。
