# 桌面端首次连接检查（只读）

当前不是 M00 开发任务。先明确自己是 Codex 开发者还是 agy 审核者。读取 AGENTS.md、README.md、docs/06-desktop.md、docs/local-toolchain.md、tracking/status.md。agy 还需读取 .agents/rules/relayim-review.md。

在实际远程终端执行 pwd、git rev-parse --show-toplevel、git branch --show-current、git rev-parse --short HEAD、git status --short --branch、uname -s，并用 docs/local-toolchain.md 的只读版本命令检查工具。只查看当前 shell 中 http_proxy、https_proxy、no_proxy、HTTP_PROXY、HTTPS_PROXY、NO_PROXY 是否非空，可汇总数量，不输出值或其他环境变量。无需强制代理变量齐全，只如实记录实际会话。

最终报告以下字段：ROLE、PROJECT_ROOT、BRANCH、HEAD、WORKTREE、OS、CMAKE、CTEST、BOOST、CURRENT_MODULE、RULES、PROXY_KEYS、具体异常。与用户此前给定的 Ubuntu 根目录和当前 Git 基线核对，M00 应 READY。全部必要路径、工具和规则可读取才报告 PREFLIGHT=PASS，否则明确 BLOCKED 或待确认。只读，不创建文件、改代码、提交 Git、安装依赖、修改任何代理配置，停止在 M00 开始之前。
