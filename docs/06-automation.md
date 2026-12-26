# 一条命令启动 Codex 与 agy 自动协作

运行环境为 Ubuntu 24.04、Python 3.10+、本地 Git 和两个已登录 CLI。Windows 可以用 SSH 启动 Ubuntu 端的控制器。桌面应用不必切换聊天窗口。脚本管理自己启动的任务，不会监听已有桌面会话。

## 1　只做一次的准备

新项目解压到一个独立目录，不要覆盖旧项目。已在使用旧启动包时，只复制新版的 tools/relay.py、tools/RelayIM-Windows.ps1、tests/automation 和这份文件，手动保留已有进度。运行前确认两款工具均获准处理仓库内容，使用测试用数据。不要把私钥、个人信息、生产密码放进仓库。订阅额度和 API 计费遵循各自已登录的账号及配置。

先在实际开发用的 Ubuntu 用户下运行。下方安装命令仅在缺少对应 Ubuntu 包时使用，不会安装或覆盖 Boost。

```bash
sudo apt update
sudo apt install git python3 build-essential cmake ninja-build bubblewrap libnotify-bin
command -v codex
command -v agy
codex --version
agy --version
codex login status
agy --help
python3 tools/relay.py doctor
```

按 [Codex 非交互文档](https://developers.openai.com/codex/noninteractive/) 与 [Antigravity CLI 文档](https://antigravity.google/docs/cli/headless/) 配好 CLI。分别交互运行 codex 和 agy 完成首次登录后退出。agy 必须是支持 -p、--output-format json、--json-schema 和 --sandbox 的 Antigravity CLI。仅有 IDE 启动命令不够。若两台机器均安装，脚本只使用 Ubuntu 的 PATH、登录和代理。doctor 只做本机能力检查，不发送模型请求。

若是首次解压且不在任何仓库内，在项目根目录初始化。已有仓库只需切到独立开发分支，检查并保存基线。自动运行要求有提交、工作区干净且分支名不是 main 或 master。

```bash
git init -b main
git add README.md AGENTS.md .gitignore contracts docs examples prompts tests tools tracking
git diff --cached --stat
git commit -m "docs: initialize RelayIM automation"
git switch -c feat/relayim
```

## 2　日常使用

```bash
python3 tools/relay.py run
```

控制器找到 tracking/status.md 里唯一的 READY 模块。比如首轮 M00，流程如下。

1. Codex 在当前开发分支的工作区实现模块，并写手册、笔记和交接。进度、契约与评审规则由控制器保护。候选变更保留在本地，自动流程不提交、不合并、不推送。
2. 控制器复制已追踪及未被 Git 忽略的源码，自动计算候选摘要。在新临时目录运行 debug 预设的 CMake 配置、构建、当前模块标签 CTest 与全量默认 CTest，检查 JUnit。缺少文档、构建失败、零用例或跳过用例都不能通过。
3. 向 agy 提供另一份源码副本、改动清单、差异和测试摘要。agy 静态审核并推演边界反例，控制器检查返回的 JSON、模块、候选摘要、一次性票据及证据。只有 PASS 且源文件保持一致才能进入 VERIFY。票据用于防止串轮，无法证明审阅质量。
4. CHANGES 或测试失败时自动把反馈发送给 Codex，然后重新构建和送审。每次最多四轮，包含首次实现。单次 Codex 上限 60 分钟，agy 30 分钟，每条测试命令 15 分钟。连续返修不改变被拒候选、达到上限或发生工具错误会停止，避免无限消耗额度。
5. 进入 VERIFY 时终端响铃并打印手测路径，运行目录写 NOTICE.txt。检测到 notify-send 时尝试发送 Ubuntu 桌面通知。在纯 SSH 下桌面通知可能不可见，Windows 建议用下面的启动入口。

运行时别在同一个仓库并行编辑或暂存文件。所有普通通知均为本机通知，不涉及邮件、聊天机器人或云端推送。控制器不把模型输出当 shell 命令执行。

## 3　收到提醒后

查看当前模块和日志位置，照 docs/testing/Mxx.md 操作，记录复测与个人理解。根据结果选择一条命令，示例文字替换为实际观察。

```bash
python3 tools/relay.py status
python3 tools/relay.py accept --note "本人实际测试操作、观察结果与复述要点"
```

如果本人复测有问题，不执行 accept，改用下方命令重跑修改和评审。旧候选被编辑后原 PASS 失效。

```bash
python3 tools/relay.py rework --note "说明实际失败步骤和预期结果"
```

accept 只写验收文档和进度表，将本模块标为 DONE、下一模块置 READY。检查 git status、git diff 和未追踪文件，自己提交确认后的结果。提交后再次 run 就能处理下一模块。没有自动跨模块开发。

## 4　Windows 弹窗

在 Windows 保存 tools/RelayIM-Windows.ps1。适用于已有 SSH 别名且远程路径只含英文、数字、点、斜杠、短横线与下划线的情形。先从 Windows PowerShell 验证非交互 SSH 可以找到工具。示例中的 ubuntu-dev 和绝对路径都要换成实际值。

```powershell
ssh ubuntu-dev "cd /home/dev/RelayIM && python3 tools/relay.py doctor"
.\RelayIM-Windows.ps1 -SshHost ubuntu-dev -ProjectPath /home/dev/RelayIM
```

这是 run 的替代入口，不要在两边重复启动。保持 PowerShell 窗口和 SSH 在线。命令返回时会显示成功、暂停或 SSH 中断的提示。脚本不修改执行策略。若 SSH 环境找不到 CLI，先对比 command -v 和 PATH，检查现有非交互 shell 设置，避免覆盖已经可用的代理配置。希望关闭终端继续运行时，可用 Ubuntu 的 tmux 会话单独启动 run，此时通过 status 查看结果，Windows 弹窗入口不跟踪 tmux 作业。

## 5　失败恢复

|现象|处理|
|---|---|
|登录、代理、模型额度或权限失败|核对实际 SSH 会话，恢复后执行 python3 tools/relay.py resume。若未创建运行状态则用 run|
|收到 BLOCKED|查看状态提供的日志路径，按需读 writer.json、codex.log、test.log、review.json、agy.log 或 agy.json。先核对依赖、版本和证据，再 resume|
|四轮后仍有问题|阅读最后报告，明确本批处理意见后使用 rework --note。上限不会自动重置|
|验收候选已变|停止 accept，检查改动，执行 rework --note 重新送审|
|SSH 或操作系统中断|先确认旧进程已退出，检查 git status 和 relay.py status，再决定 resume。控制器使用本地排他锁防止重复启动|
|受保护文件变化|查看差异，在保留个人改动的前提下人工解决。设计与流程变更使用单独任务，禁止自行删除整个仓库或清空进度|

状态及原始报告写在 Git 目录的 relayim 子目录，日志可能含私有信息，禁止未经脱敏上传。评审通过后，复测摘要会保存在 docs/review。控制器不转发原始认证环境，两个 CLI 仍继承本机已有的登录和代理环境。授权前请自行核对所用 CLI 的本地配置、插件与权限。独立副本能减少误改，不提供针对恶意代理的完整隔离。

## 6　构建和验收边界

- 默认用 bubblewrap 将控制器的编译与 CTest 放入隔离目录，限制网络及主机文件访问。默认可见系统编译工具和 /opt/relay-deps 下的只读依赖。请用这个独立前缀准备 Boost 1.92.0 等组件。无网络测试应使用可重建的本地依赖。不会自动安装系统库或修改用户权限。
- 真实 MySQL、Redis、Docker、外部网络和系统故障实验需要独立实验环境。它们必须在对应任务的证据中说明，控制器不会自动管理外部容器或强制终止系统服务。若关键证据缺失，应给 BLOCKED。通用 CTest 门槛无法替代模块专属的真实集成实验。
- 仅在已自行隔离、没有重要个人数据且愿意在当前系统权限下执行生成代码的测试虚拟机中，可以显式对 doctor 和 run 等加 --local-tests。该选项把控制器的编译及 CTest 放在本机临时副本中运行，不改变 Codex 或 agy 权限。不可用于不可信仓库。
- 本项目没有授权无人值守全权限模式。未授权的工具调用可能被拒绝，不要为了通过审核直接放开所有权限。不能把退出码为零或报告中出现 PASS 字样当作独立证明。
- 测试协议要求 CMake debug 配置、构建、测试三套同名 preset，各模块用 M00 等精确 CTest 标签。标准运行禁止跳过用例。缺真实外部环境时单独列出集成套件状态。
- 当前副本模式不支持 Git 子模块、符号链接和超过 8 MiB 的单个源码文件。依赖和构建产物应放在仓库外或被忽略的构建目录。文件名拦截只覆盖部分明显的敏感文件，送审前仍需清理个人数据和密钥。

## 7　不消耗模型额度的验证

```bash
python3 tools/check_plan.py
python3 -m unittest discover -s tests/plan -v
python3 -m unittest discover -s tests/automation -v
```

自动化测试会在临时 Git 仓库中用模拟 CLI 及构建工具执行端到端流程，覆盖返修、停止、异常回包、候选变化、零用例、本人验收等。它们不能验证真实账号、实际模型响应、Ubuntu 沙箱或 Windows 弹窗。首次实际调用请从 M00 开始检查。
