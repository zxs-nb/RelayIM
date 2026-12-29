# M09 面试复习资料（审核后）

- **模块**：M09（小群一致性与扇出）
- **最终 PASS 候选（完整 Git 哈希）**：`ccc14ec25c28324934a73fa540858c54bb879bf0`（分支 `feat/m09-groups`，基线 `8001d137f8e42338693cab09587a1356ed85dc40`）
- **独立审核报告**：[M09-r1.md](../review/M09-r1.md)（裁决 `PASS`，0 项确认 P0/P1/P2 缺陷）
- **实测范围说明**：四预设全量回归（Debug `54/54`、Release `53/53`、ASan `54/54`、进程级 `setarch -R` TSan `54/54`）与独立反例 `CE-1`/`CE-2`/`CE-3` 已实测通过；默认 ASLR 下 TSan 映射受限（`1/7`，退出 `8`，0 data race）；**不含**群发进程强杀故障注入（M10）、MySQL 崩溃恢复、32 人大并发写放大 P99/锁等待基准（M11）以及本人 M09-B 验收记录。

## 1　一页速记

- **解决的问题**：实现最多 32 人的小群创建、开放加入、群发扇出与离线补拉，保证成员快照在群行锁内确定、除发送者外每名目标恰有一份持久收件箱记录、部分写入失败整组回滚、重试老键不补发。
- **核心设计**：① `chat_groups` / `group_members` / `group_fanout` 三表分离；② 加入与群发统一先 `FOR UPDATE` 锁 `chat_groups` 主键再按 `(gid, uid)` 升序锁读成员（`LIMIT 33`）；③ 扩充 M03 `Statement::then` 在同一事务回调完成后单次安全扩容；④ 复用 M05 发送键仲裁与 `LAST_INSERT_ID()` 链路，按数值 `uid` 升序锁定 `inbox_head`；⑤ 仅新群发 `COMMIT` 确认后逐收件人触发提示。
- **关键 API**：`Statement::then()`、`lock_group()` / `read_members()` / `decode_members()`、`GroupService::start()`、`group_plan()`、`Session::send_message()`。
- **常见坑**：① 32 人群只写 31 份（发送者不进自己收件箱）；② 两次租借读成员再写消息会丢群锁导致快照错位；③ 不按 `uid` 数值升序锁 `inbox_head` 容易和并发私聊/群发形成死锁；④ 在 `messages` 与 `inbox` 之间插入带自增列的表会污染 `LAST_INSERT_ID()`；⑤ 误用 `VARCHAR` 默认排序规则比群名会折叠大小写和尾空格；⑥ 忘记升级旧 CLI 导致混合 `PAGE` 阻塞后续私聊。
- **30 秒讲述参考稿（待本人确认修改，勿直接当作本人实操经历）**：
  > “在 RelayIM 的 M09 小群模块里，我采用 32 人上限的写扩散模型：加入和群发统一先锁 `chat_groups` 行并按 `uid` 升序锁读成员快照，再通过给事务状态机扩展的 `Statement::then` 在同一个事务里动态追加 `messages`、`group_fanout` 和最多 31 组按 `uid` 升序加锁的收件箱投递 SQL。这样既复用私聊的 `(sender_id, cid)` 幂等仲裁和逐人连续 `seq`，又能保证任意收件人失败整组回滚、后入群成员重试老键不会补发。”
- **90 秒讲述参考稿（待本人确认）**：
  > 在 30 秒基础上依次展开三点：① **锁顺序与原子性**：双层锁序——先统一锁群行序列化加入与群发，再按严格数值升序锁 `inbox_head` 防死锁；`group_fanout` 独立记录发送时刻计划份数，避免后来入群影响核对；测试覆盖加入先行、发送先行、第 2 名收件人阻塞超时与缺头行/溢出全组回滚。② **异步生命周期与 `Statement::then`**：只在最后一步 SQL 回调完成且校验通过后才对 `statements_` 扩容，配合 `expanded_` 限制单次扩展，避免在途引用失效或无界增长；`messages` 与 `inbox` 之间无其他自增写，保证 `LAST_INSERT_ID()` 正确。③ **键空间与降级边界**：建群键独立于发送键，群发与私聊共用发送键防止跨类型重用，`VARBINARY(64)` 逐字节比对群名；`COMMIT` 确认后才发提示，Redis 宕机不影响 `STORED` 与 `SYNC` 恢复，但旧 CLI 需先升级才能消费混合页。

## 2　相关八股

|知识点|通用原理|本项目源码落点|错误用法及影响|
|---|---|---|---|
|写扩散 vs 读扩散与写放大|写扩散（Fan-out on Write）写入时复制多份但读取快；读扩散（Fan-out on Read）写入 1 份但查询需聚合与处理历史成员权限|[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L88-L110) `group_plan()`、`008_group_fanout.sql`|把 32 人小群的写扩散直接照搬到万人大群，导致单次发送持锁过久、行锁热点爆炸和存储激增|
|InnoDB 行锁顺序防死锁|多行加锁若遵循全局一致偏序（如主键升序），可消除循环等待条件，显著降低死锁概率|[membership.hpp](../../src/groups/membership.hpp#L11-L36) 统一先锁 `gid` 再 `ORDER BY uid`；`group_plan()` 升序调用 `deliver()`|不同群或私聊群发按任意顺序锁 `inbox_head`，两个事务交叉锁定 `(u1, u2)` 与 `(u2, u1)` 会触发 1213 死锁|
|事务原子性与 `LAST_INSERT_ID()`|MySQL 的 `LAST_INSERT_ID()` 是连接级状态，只记录最近一次插入 `AUTO_INCREMENT` 列生成的首值|[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L66-L106)：`group_fanout` 与 `inbox` 均无自增列|在 `messages` 与 `inbox` 之间穿插任何带自增主键的 `INSERT`，会让后续收件人写进错误的 `mid`|
|异步容器扩容与生命周期安全|对 `std::vector` 执行 `push_back`/`resize` 可能重新分配内存，使指向元素的旧引用/指针悬空|[transaction.cpp](../../src/storage/transaction.cpp#L61-L78) `Transaction::advance()` 在 SQL 回调结束后才扩容，并设 `expanded_` 守卫|在异步 `async_execute` 发起前或进行中扩容 `statements_`/`result_.results`，触发 UAF / 悬空引用崩溃|
|幂等键空间隔离与 `UNKNOWN` 语义|跨业务语义共用幂等键须严格校验 `kind`、`target_id` 和载荷全字节；`COMMIT` 出错无法判定成败|[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L31-L48)、[group_service.cpp](../../src/groups/group_service.cpp#L19-L46)；`CE-1e`、`CE-2b`|同键跨 `dm`/`group` 不校验 `kind` 导致误返回成功；把 `COMMIT` 超时当回滚会诱导客户端换键重发重复消息|
|`VARBINARY` 精确字节比较|MySQL 非二进制字符集排序规则可能忽略大小写与尾空格，无法区分原始 UTF-8 字节差异|[006_chat_groups.sql](../../db/migrations/006_chat_groups.sql)、[group_service.cpp](../../src/groups/group_service.cpp#L23-L37) `std::equal`|用普通 `VARCHAR` 等值比较判断群名幂等，导致 `"小组"` 与 `"小组 "` 被误判为相同|

## 3　面试官常见提问及追问

### Q1（基础）：群里 32 个人，为什么 `group_fanout` 和 `inbox` 只写 31 份？

- **30 秒回答**：因为当前模型按接收方维护收件箱，发送者自己不进入自己的接收箱；发送者历史由客户端本地 `pending`/`stored` 记录维护。
- **深入解释**：在 `group_plan()` 中，先校验 `intent.sender` 存在于群成员快照，再执行 `targets.erase(sender)`。如果移除后为空（群里只有发送者自己），直接返回 `EMPTY_GROUP` 且不插入 `messages` 或 `group_fanout`。满群 32 人时 `targets.size() == 31`，这也是 `008_group_fanout.sql` 中 `CHECK (recipients BETWEEN 1 AND 31)` 的来源。明确代价：发送者换设备登录不会自动同步自己发过的消息。
- **源码 / 测试证据**：[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L95-L106)、[008_group_fanout.sql](../../db/migrations/008_group_fanout.sql)；`group_A` 实测 `capacity=32 rejected=1 mid=689 copies=31`。
- **下一层追问与边界**：如果未来要求发送者换设备也能拉到自己发出的群消息，需要如何改动？须去掉 `erase(sender)`、把 `CHECK` 上限放宽到 32，并同步更新 CLI `inbox.apply` 中 `group` 禁止 `from == self_uid` 的校验。

### Q2（基础）：`JOIN_GROUP` 和 `SEND_GROUP` 同时并发，怎么保证新成员不丢不重且满群不会超员？

- **30 秒回答**：两者在事务第一步统一执行 `SELECT gid FROM chat_groups WHERE gid=? FOR UPDATE` 抢占同一把群行锁，再执行 `SELECT uid FROM group_members WHERE gid=? ORDER BY uid LIMIT 33 FOR UPDATE`。
- **深入解释**：若加入先拿锁，它会看到 `<32` 人并插入丙后提交，随后群发才获锁看到甲乙丙并给乙丙写副本；若群发先拿锁，它只看到甲乙并写乙的副本提交，之后加入再插入丙，甲用老 `cid` 重试命中主库直接返回原 `mid` 不会给丙补发。第 32 和 33 人争抢最后一席同理：都在群行锁内串行计数，恰有一人成功、另一人返回 `GROUP_FULL`。老成员在满群时重入命中 `std::binary_search`，直接成功且人数不变。
- **源码 / 测试证据**：[membership.hpp](../../src/groups/membership.hpp#L11-L24)、[group_service.cpp](../../src/groups/group_service.cpp#L48-L65)；`group_A` 与 `group_C`（`mode=join` 写 2 份、`mode=send` 写 1 份）。
- **下一层追问与边界**：为什么 `read_members()` 要用 `LIMIT 33` 而不是 `LIMIT 32`？多读 1 行用来显式检测数据是否已越界（若出现第 33 行则 `decode_members()` 立即返回 `false` 回滚事务）。

### Q3（项目追问）：为什么要在 M03 的 `Transaction` 里新增 `Statement::then`，而不是分两次租借数据库连接？

- **30 秒回答**：分两次租借会在“读群成员”和“写消息+收件箱”之间释放 `chat_groups` 行锁，导致发送事务依据过时的成员快照扇出；`Statement::then` 让整个群发流程在同一个租约和事务里动态完成。
- **深入解释**：静态步骤列表在创建事务时必须预先知道 SQL 条数，但群发只有先锁群、读出成员列表后才知道需要为哪几个 `uid` 生成 3 步 `deliver()`。`Transaction::advance()` 严格在当前 SQL 回调及校验完成后（无任何在途引用）才追加 `tail` 并 `resize` `result_.results`，且用 `expanded_` 标志禁止二次扩展和非末步扩展，沿用原 `deadline_` 和 `fail()`/`close_and_finish()` 路径。
- **源码 / 测试证据**：[transaction.hpp](../../src/storage/transaction.hpp#L41-L52)、[transaction.cpp](../../src/storage/transaction.cpp#L61-L78)；独立反例 `CE-1a`（非末步扩展拦截）与 `CE-1b`（二次扩展拦截）。
- **下一层追问与边界**：如果群成员刚好是 32 人，一笔群发事务最多包含多少条业务 SQL？`1 (lock_group) + 1 (read_members) + 1 (INSERT messages) + 1 (INSERT group_fanout) + 31 × 3 (deliver) = 97` 条业务 SQL，外加 `SET ISOLATION`、`START TRANSACTION`、`COMMIT` 三条控制语句。

### Q4（项目追问）：第二名收件人写入前发生故障时，第一名已写入的副本和 `seq` 会不会残留？怎么验证的？

- **30 秒回答**：不会。全组写操作都在同一个 InnoDB 事务里，只有所有目标都成功且收到 `COMMIT` 成功响应才算提交；任一目标阻塞超时、缺头行或 `seq` 溢出都会整笔回滚，连第一名的 `inbox_head.last_seq` 也会复原。
- **深入解释**：因为按 `uid` 升序逐人加锁，第 2 人失败时第 1 人的头行更新和 `inbox` 行仍在同一事务未提交。`group_rollback` 在外部锁住第 2 人头行并等待阻塞到达后，用 `FOR UPDATE NOWAIT` 实证第 1 人头行仍被持有（错误码 `3572`），待 4s SQL 超时断连后检查 `messages`、`group_fanout`、`inbox` 全为空且三人头行全为 0，随后用原键重试两人均从 `seq=1` 开始。`CE-1c` 又补充了第 2 人缺头行和 `INT64_MAX` 溢出两种非超时故障。
- **源码 / 测试证据**：[mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L66-L110)、[tests/groups/observe.cpp](../../tests/groups/observe.cpp#L27-L56)；`group_rollback` 与 `CE-1c`。
- **下一层追问与边界**：如果 `COMMIT` 阶段本身超时（如 `CE-1e`），服务端能不能把结果当成已回滚？不能，必须返回 `UNKNOWN (retryable=true)` 并断连，客户端用原 `cid` 重试以主库仲裁结果为准。

### Q5（设计取舍）：对比写扩散与读扩散，如果以后要把群上限从 32 人扩大到 500 人，你会先测什么？

- **30 秒回答**：写扩散读快写重，读扩散写轻读重。扩大上限前必须先在隔离环境中压测不同群规模（如 2 / 8 / 32 / 128 / 500 人）下的单事务持锁时间、TPS、P99 尾延迟、死锁/锁等待超时率，以及热点接收人的 `inbox_head` 竞争。
- **深入解释**：当前实现单事务最多串行往返 97 条业务 SQL，按 RTT 放大持锁时间；人数翻 15 倍后，单条群发可能把 4s 绝对期限耗尽，且期间阻塞同群所有 `JOIN_GROUP` 与 `SEND_GROUP`。在数据证明需要改方案前不提前过度设计；若实测确实瓶颈突出，可选路径包括：① 先合并批量 SQL/减少 RTT；② 对大群切读扩散（按 `gid` 分片存群消息 + 成员游标/聚合）；③ 结合异步扇出任务（需重新定义 `STORED` 语义与补拉边界）。
- **源码 / 测试证据**：[D06 ADR](../adr/decisions.md)、[M09 任务卡](../modules/M09.md)；当前 M09 **未做**性能基准测试（M11 范围）。

## 4　现场手写或画图

### 练习 A：手写群发事务锁顺序与收件箱投递 SQL

- **前提**：MySQL `8.4`，`chat_groups`、`group_members`、`messages`、`group_fanout`、`inbox_head`、`inbox` 已建好，发送者 `uid=1` 向群 `gid=10` 群发，目标已去重排序为 `[2, 5, 9]`。
- **要求**：按正确顺序写出事务内全部 SQL（含加锁模式、递增与 `LAST_INSERT_ID()` 复用），并说明如何用独立观察连接验证“第 2 名收件人失败时第 1 名完整回滚”。
- **失败判据**：未锁群行、未按 `uid` 升序加锁、在 `messages` 与 `inbox` 之间插入自增写、漏写 `group_fanout`、或误判发送者也写收件箱。
- **本人解答**：*（待本人遮住参考答案独立完成后填写至 `docs/learning/M09-personal.md`）*
- **参考解答**：见 [membership.hpp](../../src/groups/membership.hpp#L11-L24) 与 [mysql_message_store.cpp](../../src/message/mysql_message_store.cpp#L54-L110)。

### 练习 B：画出 `Transaction::advance()` 中 `Statement::then` 的状态迁移与异常出口

- **前提**：`statements_` 初始长度为 2（`lock_group`、`read_members.then(...)`）。
- **要求**：标出 `expanded_` 检查位置、`tail` 追加和 `result_.results.resize()` 的安全时机，以及非末步 `.then`、二次 `.then`、语句超时、`COMMIT` 超时四条出口。
- **失败判据**：在异步回调完成前扩容 `statements_`；忘记 `expanded_ = true`；把 `COMMIT` 超时画成明确回滚而非 `UNKNOWN`；遗漏致命错误走 `close_and_finish()`。
- **本人解答**：*（待本人独立完成后填写至 `docs/learning/M09-personal.md`）*
- **参考解答**：见 [transaction.cpp](../../src/storage/transaction.cpp#L45-L146)。

## 5　复习安排

- **当天**：用 90 秒脱稿口述“为什么 32 人群只写 31 份 + 为什么不能两次租借读成员”。
- **第 3 天**：遮住文档重画“加入与群发抢群行锁的两种时序”和 `SEND_GROUP` 全链路流程图，核对 [M09.md](M09.md) 第 3 节。
- **第 7 天**：一次一题回答第 3 节 Q1–Q5，重点追问 `LAST_INSERT_ID()`、锁顺序与扩大群上限前的实验设计。
- **个人记录**：本人原答、疑问与复盘另存 `docs/learning/M09-personal.md`（不覆盖本文件）；简历表述须待本人完成 M09-B 亲测、确认个人理解与贡献后再形成。
