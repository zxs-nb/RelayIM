# 04　协议 v1

## 帧与错误

固定 4 字节无符号大端正文长度，紧随 1 至 65536 字节 UTF-8 JSON 对象。长度只计算编码后的正文。0、65537 及更大长度直接断开，禁止按非法长度分配。头体只收一部分时继续等待，超时或 EOF 则丢残帧。JSON 无法解析、根类型错误、非法 UTF-8、超深嵌套（上限 16）关闭。合法 JSON 但字段非法时用 ERROR 回应，连接可继续。拒绝重复成员名，若 DOM 默认覆盖，先用解析事件检查；计数与深度均需上限。

每个请求含 v=1、type、rid。rid 为 1 至 64 个 ASCII 字母、数字、下划线或短横线；每次尝试唯一。所有响应回显 v 与 rid，异步提示没有 rid。命令字段白名单，拒绝自行指定 sender_id 与 uid 伪装身份。数值 ID、seq、after、next 均使用十进制字符串，无前导零，只有游标允许 "0"，上限为有符号 64 位最大值。limit 是 JSON 整数。cid 为小写标准 UUID v4 字符串。正文 text 长 1 至 4096 UTF-8 字节，不做隐式 trim 或归一化。

M01 离线校验 PING 请求，字段限 `v`（JSON 整数 `1`）、`type`（字符串 `PING`）和 `rid`。结构错误（含同一对象内转义后相等的重复键）或无有效 `rid` 的请求直接关闭。有有效 `rid` 时，能表示为 64 位有符号或无符号整数的未知版本返回 `UNSUPPORTED_VERSION` 后关闭，其他字段校验失败返回 `BAD_REQUEST` 并可继续。M01 返回对应的判定，实际响应与关闭动作由 M02 接入。

|引入|请求与额外字段|响应与必要字段|
|---|---|---|
|M02|PING|PONG，原 rid|
|M04|REGISTER(name,password)|REGISTERED(uid)，成功后仍需 LOGIN|
|M04|LOGIN(name,password)|LOGGED_IN(uid,node)，每连接只登录一次；退出即断开|
|M05|SEND_DM(cid,to,text)|STORED(cid,mid)，允许向任意已注册的其他用户发，禁止自发|
|M06|SYNC(after,limit)|PAGE(items,next,more)，账号只来自会话；limit 1 至 50，next 等于最后 seq，空页等于 after|
|M06|服务端本机提示|CHANGED，无正文，收到即尝试同步|
|M07|跨节点提示|同 CHANGED，不改变网络协议|
|M08|FRIEND_REQUEST(to)、FRIEND_ACCEPT(peer)、FRIEND_LIST(after,limit)|FRIEND_STATE(peer,state)，state 为 pending 或 accepted；FRIENDS(items,next,more)，按对方 uid 升序分页，items 含 peer、state、direction，direction 为 in、out 或 both|
|M09|CREATE_GROUP(cid,name)、JOIN_GROUP(gid)|GROUP(gid)，创建或加入后返回，创建者自动入群；实验群开放加入|
|M09|SEND_GROUP(cid,gid,text)|STORED(cid,mid)，只发给发出时其他成员，群里只有自己返回 EMPTY_GROUP|

账号 name 用 3 至 32 字节小写 ASCII 字母、数字、下划线。password 为 12 至 128 字节测试口令，客户端交互输入，服务端只保存哈希。群名 1 至 64 UTF-8 字节。未登录仅允许 PING、REGISTER、LOGIN。M04 之后必须检查认证状态和权限。CREATE_GROUP 的 cid 与发送消息分属不同键空间。

PAGE 每项含 seq、mid、from、kind、target、text，kind 取 dm 或 group。target 为对方收件人 uid 或群 gid。按 seq 升序，读取 limit+1 行或用等价查询判断 more。逐项按实际序列化字节预算截断并将 more 设为 true，预留头尾元数据。合法单条正文即使全部转义也必须装得下，禁止返回空页且 more=true。FRIENDS 也遵循分页预算。

```json
{"v":1,"type":"SEND_DM","rid":"r1","cid":"12345678-1234-4234-9234-123456789abc","to":"2","text":"晚上一起调试"}
```

```json
{"v":1,"type":"STORED","rid":"r1","cid":"12345678-1234-4234-9234-123456789abc","mid":"41"}
```

```json
{"v":1,"type":"PAGE","rid":"r2","items":[{"seq":"1","mid":"41","from":"1","kind":"dm","target":"2","text":"晚上一起调试"}],"next":"1","more":false}
```

## 错误分类

ERROR 携带 code 和 retryable，不回传 SQL、堆栈或密码。示例见 [线样本](../examples/frames.jsonl)。缺少有效 rid 时关闭。协议版本未知时可回 UNSUPPORTED_VERSION 后关闭。

|code|处理|
|---|---|
|BAD_REQUEST、UNSUPPORTED_VERSION、NOT_FOUND、FORBIDDEN、EMPTY_GROUP、GROUP_FULL|修正请求或权限，禁止盲重试|
|AUTH_REQUIRED、AUTH_FAILED、ALREADY_LOGGED_IN、NAME_TAKEN|先处理身份问题；登录失败统一提示|
|IDEMPOTENCY_CONFLICT|同键内容不同，检查待发记录，禁止自动换键重复发送|
|BUSY、TEMPORARY、UNKNOWN|退避重试；变更命令必须保留原业务键。UNKNOWN 表示结果尚未确定|

REGISTER 若丢回复，尝试用原凭据登录确认，禁止把 NAME_TAKEN 当成成功。好友申请、通过和加入群按期望状态幂等。M00 不要求上述命令全部编译，每个模块仅注册本阶段及以前已交付类型。

## M04 会话与兼容性

认证节点通过 `--auth 1` 显式连接项目实验库。原启动命令仍可离线运行 PING，未装配认证服务时合法认证请求返回可重试的 TEMPORARY。帧、版本和 PING 保持原样。当前只识别 PING、REGISTER、LOGIN，后续命令仍按未知请求处理。

- 两个认证命令的字段恰为 v、type、rid、name、password，长度按 JSON 解码后的字节计。REGISTERED 仅确认账号和初始头行已提交，连接仍匿名。并发同名的冲突请求返回 NAME_TAKEN。
- 登录失败时，未知账号和口令不符都返回不可重试的 AUTH_FAILED，连接仍可用新 rid 再次尝试。成功后 uid 是正十进制字符串，node 在单节点实验为 A。已登录连接再次请求 LOGIN 或 REGISTER 均返回 ALREADY_LOGGED_IN。断开后新连接从匿名开始。
- 同连接按序执行。认证期间请保持连接双向打开，已经收到 FIN 的连接放弃迟到的认证结果。注册 SQL 开始后若丢失响应，账号可能已提交，按原凭据登录核对。连接身份只在当前节点、当前会话上有效。实验 TCP 只在本机回环使用，禁止输入真实账号口令。

## M05 私聊提交

沿用 v1 帧、端口和认证方式。M04 节的命令集合是当时的基线。本版另识别 SEND_DM，仍未接入 SYNC、CHANGED 或群聊。旧节点不会处理私聊，升级时先完成迁移，再更新节点。

- 请求字段恰为 v、type、rid、cid、to、text。非法字段（含额外身份字段）返回 BAD_REQUEST。合法但未登录的请求返回 AUTH_REQUIRED。发送者只取本连接已登录的 uid。
- 新键自发返回 FORBIDDEN，目标未注册返回 NOT_FOUND。历史键先核对 kind、目标和解码后正文的全部 UTF-8 字节。相同则以本次 rid 返回原 STORED(cid,mid)，不同返回 IDEMPOTENCY_CONFLICT，即使新目标是本人或不存在。以上错误均不可自动重试。
- STORED 只确认主库已提交。断线可能发生在提交前或提交后。BUSY、TEMPORARY、UNKNOWN 均可退避重试，使用新 rid 和原 cid、原目标、原文。UNKNOWN 不表明事务已回滚。重连须重新登录同一账号。没有接收端已读或送达保证。

## M06 收件箱与本机提示

沿用 v1 和 M05 的认证节点。新增 SYNC、PAGE、CHANGED。建议节点和 CLI 配套升级。M05 节点拒绝 SYNC，旧 CLI 未处理插入普通应答之间的异步提示。服务端仍接受原有命令。

- SYNC 只接受 v、type、rid、after、limit。after 为规范十进制游标字符串，limit 为整数 1 至 50。非法字段返回 BAD_REQUEST，合法的匿名请求返回 AUTH_REQUIRED。读主库排队失败返回 BUSY，其他临时失败返回 TEMPORARY。读失败不产生进度。
- 只读本连接账号收到的私聊。PAGE 的 next 指向本页实际返回的最后一个 seq，空页原样回显 after。more 表示查询时已有未返回的行，包括字节不足截断的情况。预算包括转义后所有字段，长度头另计。遇到后续提交仍须补拉。
- 本机对已确认的 STORED 结果，可向目标的每条活跃连接发送 `{"v":1,"type":"CHANGED"}`。不带 rid、身份、正文或高水位。可能重复、丢失或与其他响应交错。客户端只按本连接和请求 rid 接受 PAGE。提示只触发拉取，不能充当已读、送达或本地提交证明。

## M07 双节点提示兼容性

v1 请求、响应及 CHANGED 的字段均不变。LOGGED_IN 的 node 由接入节点配置决定，实验值为 A 或 B。M06 客户端可按原方式连接任一端口。未配置 Redis 的节点仍支持本机提示和主库同步。

- 节点间在独立 Redis 频道 `relay.v1.changed` 发布目标 uid 的规范正十进制字节串。无正文、mid、发送者、凭据或路由信息。接收方只查本机目录，发给客户端的仍是无载荷 CHANGED。CLI 的 `source=hint` 表示收到该帧，单凭帧无法区分本机和跨节点来源。
- 发布者也订阅同一频道，本机快速提示与 Redis 回流可能重复。订阅端不再转发到 Redis。通知允许合并、丢失、延迟或重复。STORED、主库收件箱和逐设备游标沿用 M05、M06 的语义。订阅恢复后客户端仍需周期补拉。

## M08 好友关系

沿用 v1 帧和登录态，先执行 005 迁移再升级节点。旧节点会把好友请求当作 BAD_REQUEST。原有命令继续可用。私聊仍允许发给任何其他已注册用户。好友变化不产生 CHANGED，按需重新查询。

- 除 v、type、rid 外，FRIEND_REQUEST 只收 to，FRIEND_ACCEPT 只收 peer，两者均为对方 uid 的规范正十进制字符串。FRIEND_LIST 只收 after、limit，与 SYNC 同样校验字符串游标和 1 至 50 的整数。非法字段返回 BAD_REQUEST，合法匿名请求返回 AUTH_REQUIRED。本人 uid 只取连接的登录结果。
- 首次申请成功返回 FRIEND_STATE，peer 为对方 uid，state 为 pending。相同或反向申请返回已有状态，不改变申请方向。只有原接收方能显式通过，返回 accepted，接收方重复通过仍成功。双方再次申请均得到 accepted。
- 向自己申请、接受自己或通过自己发出的申请均返回 FORBIDDEN，最后一条也适用于已通过的关系。申请目标未注册或接受时当前账号与 peer 没有关系，返回 NOT_FOUND。第三人不能指定别人的账号代为通过。上述业务错误不可重试。BUSY、TEMPORARY 可退避，写入结果不确定返回 UNKNOWN，用新 rid、同一账号和原操作对象重试或查询列表核实。
- FRIENDS 同时包含待处理和已通过关系。pending 的 direction 对申请人为 out，对接收方为 in，accepted 恒为 both。按对方 uid 数值升序，严格大于 after。next 是本页最后一个 peer，空页原样返回 after。more 只表示该次查询有后续行。各页不共享快照，重新从 "0" 开始才能刷新游标之前的新关系或状态变化。此游标独立于收件箱 seq。

例如 uid 7 申请 uid 2，随后 uid 2 查询收到的申请并接受。以下每两行是同一连接的一问一答。

```jsonl
{"v":1,"rid":"a1","type":"FRIEND_REQUEST","to":"2"}
{"v":1,"rid":"a1","type":"FRIEND_STATE","peer":"2","state":"pending"}
{"v":1,"rid":"b1","type":"FRIEND_LIST","after":"0","limit":20}
{"v":1,"rid":"b1","type":"FRIENDS","items":[{"peer":"7","state":"pending","direction":"in"}],"next":"7","more":false}
{"v":1,"rid":"b2","type":"FRIEND_ACCEPT","peer":"7"}
{"v":1,"rid":"b2","type":"FRIEND_STATE","peer":"7","state":"accepted"}
```

## M09 小群

继续使用 v1 和会话登录身份。先迁移到 008，升级所有需要接收群消息的 CLI，再开放新节点群命令。旧节点会拒绝新命令，旧 CLI 遇到含 group 的 PAGE 会保留原进度，后续私聊也会被这一页挡住。升级 CLI 后用同一 profile 重登补拉。

- 除 v、type、rid 外，CREATE_GROUP 只收 cid、name，JOIN_GROUP 只收 gid，SEND_GROUP 只收 cid、gid、text。沿用 UUID v4、规范正十进制字符串和 UTF-8 字节限制。非法字段返回 BAD_REQUEST，合法匿名请求返回 AUTH_REQUIRED。实验群开放加入，不要求好友关系。
- 创建者自动入群，返回 GROUP(gid)。同一创建者、同一建群键、同样的群名字节返回原 gid，改名返回 IDEMPOTENCY_CONFLICT。加入成功也返回 GROUP(gid)。上限含创建者共 32 人，满群时已有成员重复加入成功，新人返回 GROUP_FULL。
- 加入或新键发送时群不存在返回 NOT_FOUND。新键群发先检查发送者属于该群，否则 FORBIDDEN。只有自己时返回 EMPTY_GROUP。业务拒绝不分配消息，不能盲重试。临时错误沿用 BUSY、TEMPORARY、UNKNOWN。重连后用相同身份、原业务参数和新 rid 重试。
- 群发与私聊共用发送键。已提交键按 kind、目标和原文字节核对，相同则返回原 STORED(cid,mid)，不同则 IDEMPOTENCY_CONFLICT。建群键与发送键独立。STORED 的确认边界与 M05 相同。
- 群发只写发送事务锁定的其他成员。之后加入的成员不会因重试获得旧消息。PAGE 中群消息的 kind 为 group，target 为 gid，from 为发送者 uid，与私聊共用本账号的 seq。仅新群发确认提交后按实际收件人尝试 CHANGED。建群、加入和历史群发命中不触发提示。提示可丢失，仍依靠 SYNC 恢复。
