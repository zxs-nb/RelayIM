# 05　数据契约与事务验收

## MySQL 8.4 / InnoDB

以下为迁移输入。M03 建迁移机制，M04 建账号及头行，M05 建消息和收件箱，M08 与 M09 分别建好友与群表。每个模块只添加当前所需表，用空库安装和从前一版本升级两条路径检查。首版不做物理删除。索引名应能出现在错误诊断和 EXPLAIN 证据中。

|表|关键列与约束|访问模式|
|---|---|---|
|users|uid BIGINT 正自增主键，name VARCHAR(32) ASCII 二进制排序唯一，pass_hash VARBINARY(255)，created_at DATETIME(6)|按名登录，哈希只由认证服务读取|
|inbox_head|uid 主外键指向 users，last_seq BIGINT 非负默认 0|注册同事务插入；写消息按 uid 锁单行|
|messages|mid BIGINT 自增主键，sender_id 外键，cid BINARY(16)，kind、target_id、body VARBINARY(4096)、created_at，唯一 (sender_id,cid)|cid 按 UUID 规范字节序存，比较完整业务载荷。多态 target 由事务校验|
|inbox|uid、seq、mid 均为 BIGINT，主键 (uid,seq)，唯一 (uid,mid)，另有 mid 索引；uid 和 mid 分别有外键|按 uid 做范围扫描，再按主键查正文|
|friendships|lo、hi 组成主键，lo 小于 hi；requested_by 为二者之一，state，索引 (hi,lo)，用户外键|双向只存一行，按两段索引分支查询，合并排序后取 limit+1|
|chat_groups|gid 主键，owner_id 外键、create_cid、name、created_at，唯一 (owner_id,create_cid)|同键重试核对群名，锁群行以序列化成员变更|
|group_members|主键 (gid,uid)，索引 (uid,gid)，群与用户外键|在群行锁保护下计数、加入与读成员。上限包含创建者|
|group_fanout|mid 主外键引用 messages，recipients 为 1 至 31|按 mid 核对发送时目标数与实际收件箱份数|

所有业务必填列非空。时间统一 UTC，只作展示。查询与写入都用绑定参数，SQL 结构由代码白名单决定。建议在租约上显式设定事务隔离 READ COMMITTED 并验证，读取群成员使用锁定的当前数据；禁止将未经重置的会话设置传给下一个租户。主库读取避免复制滞后干扰实验。不要以应用层先查后写代替唯一约束。

## M03 迁移与租约

- 独立迁移进程在一条新连接上获取与库名关联的命名锁。先运行 `000_schema_migrations.sql` 建立版本账本。从 `001_*.sql` 起连续编号，每文件一条可信 SQL，成功执行后才写版本号和文件名。账本必须是当前清单的前缀。
- 已发布迁移只追加。需要新建表时，当前机制要求 DDL 可以安全重跑。DDL 和账本记录之间若发生中断，下一次执行从同一版本开始。M03 账本按版本号和文件名核对，脚本文本的版本通过 Git 管理。MySQL 的 DDL 会隐式提交，该行为见 [MySQL 8.4 原子 DDL 说明](https://dev.mysql.com/doc/refman/8.4/en/atomic-ddl.html)。
- 异步事务持有单一租约，在开始前为该会话设置 READ COMMITTED。事务步骤限受信任的查询和事务安全 DML，值由 Boost.MySQL 参数格式化绑定。收到 COMMIT 的成功响应才交付结果。已发起的 COMMIT 若返回错误则报告 UNKNOWN。写失败回滚，传输失效时交由池重置或重连。
- 获取租约的排队上限和到期均归为 BUSY。停止池的失败归为不可用。SQL 执行限期独立于租借期限，会话变量和未完成事务随连接重置清理。

## 关键 SQL 形状

```sql
SELECT last_seq FROM inbox_head WHERE uid = ? FOR UPDATE;
UPDATE inbox_head SET last_seq = last_seq + 1 WHERE uid = ?;
INSERT INTO inbox(uid, seq, mid) VALUES (?, ?, ?);

SELECT i.seq,m.mid,m.sender_id,m.kind,m.target_id,m.body
FROM inbox AS i JOIN messages AS m ON m.mid = i.mid
WHERE i.uid = ? AND i.seq > ?
ORDER BY i.seq LIMIT ?;
```

上面前三条在同一事务中执行，seq 绑定已锁定旧值加一。检查每次更新的行数，溢出主动失败。最后一条为独立分页查询。查询分页使用实际返回的最后 seq；不得用页号乘页长。锁定读与提交状态机见 [可靠性设计](../docs/03-delivery.md)。

## 自测时的只读核对

在专用空测试库中替换下面的账号、键。每轮使用全新测试账号或记录起始 seq。固定键只用于独立样例。

```sql
SET @sender = 1, @receiver = 2;
SET @cid = UUID_TO_BIN('12345678-1234-4234-9234-123456789abc');
SELECT COUNT(*) AS message_count, MIN(mid) AS mid
FROM messages WHERE sender_id=@sender AND cid=@cid;
SELECT i.uid, COUNT(*) AS copies, MIN(i.seq), MAX(i.seq)
FROM messages m JOIN inbox i ON i.mid=m.mid
WHERE m.sender_id=@sender AND m.cid=@cid GROUP BY i.uid;
SELECT h.uid,h.last_seq,COUNT(i.seq) AS n,COALESCE(MAX(i.seq),0) AS max_seq
FROM inbox_head h LEFT JOIN inbox i ON h.uid=i.uid
WHERE h.uid=@receiver GROUP BY h.uid,h.last_seq;
```

私聊首两条预期为一条消息、目标一份。群发第二条每名目标各一份，发送者零份。无历史清理时第三条 last_seq、n、max_seq 相等；同时检查序号从 1 开始。大库上把核对限定在测试账户。故障报告附上事务隔离、innodb_flush_log_at_trx_commit、是否开启 binlog 和 sync_binlog 的实际值，单实例实测无法证明磁盘损坏后可恢复。

## 本地库

每个测试设备独立 SQLite 路径。pending(account,cid,kind,target,body,state,mid) 主键 (account,cid)。received(account,seq,mid,body,...) 主键 (account,seq) 且唯一 (account,mid)。progress(account,last_seq) 按账号唯一。发送前写 pending，收到 STORED 验证键再更新该行。收到 PAGE 时开启本地事务，验证连续性并逐项写入，再更新 progress，统一提交。禁止在本地库保存口令。设备重装从零拉取收到的历史。

## M04 账号迁移

M03 空账本按顺序追加 `001_users.sql`、`002_inbox_head.sql`，全新安装同样先执行 000 引导。迁移完整后再启动认证。旧清单访问新账本会被拒绝，保留新清单及实验卷，不回删版本行。M03 手册中的零业务版本为该模块基线的观察值。

注册在同一租约和事务内先向 users 插入账号名、libsodium 编码哈希及 UTC_TIMESTAMP(6)，再以该连接的 LAST_INSERT_ID() 插入 inbox_head，last_seq 默认 0。以第一条 INSERT 返回的自增值作为响应 uid。失败回滚可能留下自增间隙。名字冲突由 uq_users_name 裁决，只有第一条写出现重复键才映射为 NAME_TAKEN。登录按名字读取 uid 与二进制哈希，归还租约后执行校验。此版本仅产生和接受当前交互档参数，变更参数前需安排兼容读取与升级。

## M05 私聊迁移和原子写入

在 002 之后追加 [003_messages](../db/migrations/003_messages.sql) 和 [004_inbox](../db/migrations/004_inbox.sql)。只新增表，保留账号和初始头行。旧迁移清单拒绝新账本，回退节点时保留四版清单与数据卷。无双写或历史回填。

1. 在主库按 uq_messages_sender_cid 查已提交结果。UUID_TO_BIN 使用默认字节序，body 以二进制参数绑定。命中时按 kind、target_id 和完整字节比较。未命中仍由唯一索引仲裁。
2. 新事务先核实目标用户，再插 messages。按 uid 锁定 inbox_head，缺行或 last_seq 已到有符号 BIGINT 最大值时报警并回滚。按上文 SQL 形状递增，实际以同租约的 `INSERT ... SELECT uid,last_seq,LAST_INSERT_ID() FROM inbox_head WHERE uid=...` 写入。此时锁仍在，读到的值等于旧值加一。两次 INSERT 之间不得穿插其他自增写入。三次写入都要求影响一行。
3. 只有消息 INSERT 的重复键且回滚确认后，才重新租借并按发送键查证。未查到返回 TEMPORARY。收件箱约束错误不能转成成功。目标不存在也要在回滚后复查历史键。死锁或锁等待超时在回滚确认后最多重试两次。提交结果不明返回 UNKNOWN。mid 允许有空洞。
4. CLI 的 `build/cli/<profile>.sqlite3` 只实现 pending，账号键为登录名与服务端 uid 用冒号连接。每个独立实验库使用不同 profile。SQLite 本地事务提交后才发包，核对 v、rid、cid 和正十进制 mid，再将同账号原键标为 stored。已确认的 mid 不可改写。错误或中断保留原记录，不自动换键或跨账号重发。文件是明文实验数据，保留用于恢复，不得提交或附到日志。

## M06 本地接收与恢复

MySQL 仍用 004 账本，按上文分页 SQL 绑定会话 uid、after 和 limit+1。在同一条查询中读已提交的消息与关联行。不删除服务端历史，不存设备游标。

CLI 在原 profile 文件上按需建表，保留 pending。received 的列为 account、seq、mid、sender、kind、target、body。seq 与 progress.last_seq 使用 SQLite INTEGER，其余字段为 TEXT。账号键沿用 M05。换库或换设备必须使用独立 profile。

每次按本地已提交游标请求。用 BEGIN IMMEDIATE 串行本地写入，核对从请求 after+1 开始的每一项、目标账号、条数与 next。覆盖旧范围时逐项核对全部载荷。新行必须同时通过 (account,seq) 主键与 (account,mid) 唯一约束。只在整页成功且新进度更大时更新 progress，同一事务提交。空页、重复页不得回退进度。缺口或映射冲突整页回滚，保留原游标重试，持续失败提示检查。history 只展示已落地的序号与标识，不打印正文。

## M08 单行好友关系

在 004 后追加 [005_friendships](../db/migrations/005_friendships.sql)。全新安装按 000 到 005 执行，升级仅加表，不回填或改写旧数据。旧版迁移清单拒绝新版账本，回退节点保留 005 清单、表和卷。

- 将登录 uid 与对方 uid 按数值取小、大作为 lo、hi。两端外键引用 users。主键 (lo,hi) 和检查约束保证正数、严格升序、申请人为一端，state 只允许精确的 pending 或 accepted。requested_by 在通过后仍保留。
- 申请在单一事务中核实目标存在，插入 pending。主键冲突时做无变化更新，保留原申请人和状态，持锁回读结果。接受先按主键 SELECT ... FOR UPDATE，缺行回滚。更新同时限定主键、requested_by 等于对方且 state 为 pending。按锁定的原状态和影响行数区分本人越权、首次通过与接收方重试。写成功响应只在 COMMIT 确认后发出。
- 列表在主库一条语句中读取两段，各自和最外层都绑定 limit+1。lo < hi 保证两段不重叠，外层最多合并 102 行。首段可用 PRIMARY，次段可用 idx_friendships_hi_lo。只取前 limit 项，额外一行用于 more。当前每项仅有固定枚举和最多 19 位的 uid，最大页远小于 65536 字节，序列化后再检查实际长度。

```sql
(SELECT hi AS peer,requested_by,state FROM friendships
 WHERE lo=? AND hi>? ORDER BY hi LIMIT ?)
UNION ALL
(SELECT lo AS peer,requested_by,state FROM friendships
 WHERE hi=? AND lo>? ORDER BY lo LIMIT ?)
ORDER BY peer LIMIT ?;
```

## M09 小群快照和扇出

在 005 后依次追加 [006 群](../db/migrations/006_chat_groups.sql)、[007 成员](../db/migrations/007_group_members.sql)、[008 扇出计数](../db/migrations/008_group_fanout.sql)。空库从 000 引导。只加表，旧消息无须回填。旧清单拒绝新账本，回退时保留新清单、表和卷。旧 CLI 对 group 的兼容限制见[协议](protocol.md#m09-小群)。

1. 创建按 (owner_id,create_cid) 唯一键插入或做无变化更新。持锁读回 gid 和 VARBINARY(64) 群名，逐字节比较，匹配才幂等写入创建者。二者一次提交。gid 允许空洞。
2. 加入和新群发先按 gid 锁 chat_groups 主键，再按 (gid,uid) 升序锁定读取成员，最多读 33 行用于识别越界。已有成员重复加入直接成功，其他人只在不足 32 人时写入。群发要求发送者在集合中，去掉本人后必须还有目标。
3. 复用 M05 主库查键、唯一键仲裁、重复键回滚复查、限次锁重试与提交确认。群不存在、非成员或空群时也在确认回滚后复查发送键。命中历史记录只返回原 mid，不查现有成员。新键写 messages 后写 group_fanout，mid 既是主键也是引用 messages 的外键，recipients 记录计划份数 1 至 31。每个目标按 uid 数值升序执行 M05 的锁头、递增、插入。其间没有其他自增写入。全部步骤同一租约、一个事务，失败不保留部分计数、头行进度或收件箱副本。
4. CLI 在 pending 中区分 dm 和 group，群发 target 是 gid。建群前另存 group_creates(account,cid,name,gid)，主键为 (account,cid)，确认前 gid 为空，确认后不可改写。两种键可同值。received 对 dm 校验本人收件 uid，对 group 校验正数 gid、排除本人发送，重复页仍逐字段核实。

按单个群核对计划和实际份数。绑定本次 gid，发送者副本数必须为零，计划与实际相等。成员集合可能已变化，不能用当前成员数倒推历史。

```sql
SELECT m.mid, f.recipients, COUNT(i.uid) AS copies, COALESCE(SUM(i.uid=m.sender_id),0) AS self_copies
FROM messages m LEFT JOIN group_fanout f USING(mid) LEFT JOIN inbox i USING(mid)
WHERE m.kind='group' AND m.target_id=? GROUP BY m.mid;
```
