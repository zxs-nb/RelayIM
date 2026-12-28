# M05 第 1 轮开发交接

**REVIEW，r1 待本人提交。** 分支 `feat/m05-direct-message`，起始基线 `7dd1660db5e9ac0ef7b4ab0696e981e53bf5afe0`。开工前工作区干净，HEAD、main、本地 origin/main 与 feat/m04-auth 一致。`git merge-base --is-ancestor feat/m04-auth main` 退出 0。已核对 M04 的[验收记录](../testing/M04.md#本人记录)、r2 PASS 后的归档差异和保留分支。没有执行 fetch、提交或合并。本人检查提交后由 agy 读取实际 HEAD，对比基线并独立写 `docs/review/M05-r1.md`。未验收，M06 仍 WAIT。

## 本轮范围和改动

|文件|开发事实与跨模块接入理由|
|---|---|
|[command_parser.hpp](../../src/protocol/command_parser.hpp)、[command_parser.cpp](../../src/protocol/command_parser.cpp)|沿用 M01 的重复键、帧、版本和 rid 校验。新增 DirectMessage 值对象，验证精确字段、UUID v4、正十进制目标和解码后正文长度。|
|[main.cpp](../../src/app/main.cpp)、[listener.hpp](../../src/net/listener.hpp)、[listener.cpp](../../src/net/listener.cpp)、[session.hpp](../../src/net/session.hpp)、[session.cpp](../../src/net/session.cpp)|沿用 --auth 1 的实验连接池，装配服务并注入会话。发送者只读 strand 上的 uid。暂停读链，弱引用回到原 strand，复核连接、关闭标志与 uid，复用既有写队列。断开不撤销在途事务。|
|[send_message.hpp](../../src/message/send_message.hpp)、[send_message.cpp](../../src/message/send_message.cpp)|SendMessage 依赖 MessageStore。单次 Request 持有原意图与回调，先读历史，未命中拒绝自发或申请原子写入，按错误分类决定复查和有限重试。|
|[mysql_message_store.hpp](../../src/message/mysql_message_store.hpp)、[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp)、[003](../../db/migrations/003_messages.sql)、[004](../../db/migrations/004_inbox.sql)|MySqlMessageStore 实现主库查证和私聊提交，迁移只追加 messages 与 inbox。|
|[transaction.hpp](../../src/storage/transaction.hpp)、[transaction.cpp](../../src/storage/transaction.cpp)|M03 原接口提交后才交付结果。新增可选 Statement::require，在事务内检验查询与 DML 结果，失败走原回滚路径。未配置校验的旧调用不变。|
|[main.py](../../clients/cli/main.py)、[outbox.py](../../clients/cli/outbox.py)|CLI 新增 dm、pending、retry。按 profile 分文件，按账号分键，本地先提交、服务端确认后再写 mid。只列待发键，不打印正文。|
|[CMakeLists.txt](../../CMakeLists.txt)、[tests/message/](../../tests/message/)|增加业务库、测试与只读核对器。parser_test.cpp、service_test.cpp、outbox_test.py 测协议、用例与待发箱。key_demo.cpp、mysql_test.cpp 验唯一键和事务。integration.py、commit_barrier.hpp、observe.cpp、conflict.py 验连接竞争、CLI、故障与 SQL。隔离库沿用 CTest 资源锁。|
|[auth/mysql_test.cpp](../../tests/auth/mysql_test.cpp)、[auth/cli_test.py](../../tests/auth/cli_test.py)|四版清单新增外键，需要按依赖序重建迁移夹具。保留缺头表和同名竞争用例，增加已有账号的 002→004 升级。PTY 帮助类允许指定隔离 profile，旧默认值不变。|
|[协议](../../contracts/protocol.md)、[存储](../../contracts/storage.md)、[总手册](../testing/manual.md)、[手测及证据](../testing/M05.md)、本交接和[进度](../../tracking/status.md)|说明兼容性、事务边界、故障复现和本人待填项。|

## 复审核心

1. **唯一键和冲突。** `lookup` 返回已提交历史或缺失，读写分离会多一次租借，预读本身不排他。并发未命中仍由 uq_messages_sender_cid 裁决。只有消息 INSERT 的重复键且回滚确认后才重新按原键读，查不到旧行不返回成功。比对 kind、目标、原始字节，含嵌零和尾空格。目标不存在也在回滚后复查。自发判断前已按原键查过历史。锁冲突明确回滚后最多再试两次。COMMIT 报错为 UNKNOWN，不在该租约追问。
2. **头行和写入。** 私聊事务按目标存在、写消息、锁头行、递增、插收件箱执行。头行缺失、溢出、影响行数错误均终止。用同租约 INSERT ... SELECT 读取锁内新 seq 和消息自增值，避免在应用层额外保存中间值。依赖中间没有其他自增写入。消息和收件箱只在提交确认后一起对外可见。mid 允许跳号。
3. **故障屏障。** 仅 Debug 类型且启用实验集成时另编 dm_test_server，普通节点不含开关。测试夹具指定 cid 和阶段，子进程触发 SIGSTOP，父进程以 waitpid 的停止状态为证再结束该子进程。提交前在最后写成功的事务检查内，提交后在事务成功回调里、通知会话之前。独立观察连接先锁该头行等待残余事务释放。未通过业务协议提供故障入口。
4. **待发恢复。** 新命令先持久化随机 UUID。每次请求另生 rid。客户端遇可重试响应在 15 秒重试窗口内退避，最多 7 次尝试，起始 200 ms 加抖动，间隔上限 5 秒。单次 socket 超时另计。断线不保存口令，手动重连并以同一 profile 登录，用 pending 和 retry 恢复。不可重试错误不会自动重发或换键。已确认的 mid 不可改写。客户端明文 SQLite 只用于实验。

## 重跑与证据

按[甲的准备、构建及本人步骤](../testing/M05.md)执行。先独立运行 `timeout 15s build/debug/dm_key_demo`，两个会话竞争同一主键，首事务提交得到 duplicate，首事务回滚得到 inserted，退出 0。旧解析器拒绝合法请求的失败样本、初次文档检查失败与修复、所有预设命令及实际数值见[开发者实测](../testing/M05.md#开发者实测)。

- Debug、ASan、进程级 setarch -R 的 TSan 各 M05 7/7、全量 31/31。Release 不带故障节点，6/6、30/30。以上退出 0。默认 TSan 3/7、退出 8，有内存映射错误。Debug 三项集成各重复五次通过。
- Debug 20 路同键只有一个 mid。手册演练两次 mid=734，改文冲突，SQL 一份。提交前退出后首序号仍为 1，提交后丢响应重试命中 mid=342。未验证数据库提交回程被截断、真实死锁注入或介质损坏。UNKNOWN 和锁重试策略有替身测试。
- 未实现同步、通知、Redis、多节点路由、好友和群聊。请在独立忽略构建目录串行使用专用实验库。个人复测、放行和正式学习资料均待后续流程。
