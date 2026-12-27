# 首次发给 Codex

阅读 AGENTS.md、README.md、tracking/status.md、docs/modules/M00.md、docs/01-choice.md、docs/local-toolchain.md 和 docs/05-workflow.md。通过预检后担任实现工程师，仅交付 M00。确认 M00 READY、当前分支 feat/m00-toolchain，记录当前 HEAD 为模块基线，标 BUILDING。先列清依赖来源、目标、涉及文件、排除项、测试和学习 Demo，再开始工作。

使用 Ubuntu 24.04、G++ 13.3、C++17、独立 CMake 4.5.2、Ninja 和固定 Boost 1.92.0。优先复用已经验证的 /opt/relay-deps，禁止修改用户环境或全局代理。按本机工具链说明实现离线探针，确保实际编译、链接并运行所有核心组件。提供失败版本和漏链负向实验。禁止生成服务端业务、用户表和下一阶段代码。

交付 CMake 预设、探针、CTest、依赖说明 docs/toolchain.md、docs/testing/M00.md 和 docs/review/M00-handoff.md。实际运行能跑的测试，记录退出码和证据，至少包含 M00 标签用例与全量回归。在开发交接中提供最小 API Demo、源码定位、真实设计思想和测试证据，正式技术文档、关系/流程图、八股及面试题由 agy 最终 PASS 后整理。补齐交接摘要并标 REVIEW，候选哈希待用户提交。停止修改，等待用户切换 agy。不得替 agy 裁决或替本人验收，不自动提交和推送。
