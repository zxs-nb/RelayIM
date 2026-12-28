# M07 r1 返修答复

分支 `feat/m07-cluster`，模块基线 `97073ef688bd929f11e1029fed68ce4feb50fb16`。已核对 [agy 原报告](M07-r1.md) 对应的 r1 为 `3026e18ece734c3dad23e9289498204b109ee33f`，唯一父提交为上述基线。r1 裁决 CHANGES，原文保留。r2 待本人提交，独立复审结论由 agy 记录。

## D1 · 已复现并修复，待复审

先在 r1 实现上仅更新 [CTest 注册](../../CMakeLists.txt) 和[集成断言](../../tests/cluster/cluster.py)，再修改 [RedisNotifier](../../src/notify/redis_notifier.cpp)。同一组 Debug 用例从 0/3（退出 8）变为 3/3（退出 0）。

|场景|r1 实际失败|修复后观察|
|---|---|---|
|受控分片|客户端只看到 1/2 帧，节点 `received=1 invalid=2`|首帧到达后才补第二条的 uid。客户端收到 2/2 帧，`received=2 invalid=0 sub_errors=0`。|
|真实 Redis 事务突发|首条被检查的连接停在 127/128，两节点均 `received=127 invalid=6`|两条在线连接各收 128/128，重订阅后各再收 3 条。两节点均 `received=131 invalid=4`，非法计数恰好等于注入数。|
|两条合法提示中间夹入一条 `-ERR`|客户端收到 0/2，节点 `received=0 sub_errors=1`|两个提示均到达，`received=2 invalid=0 sub_errors=1`。|

Boost.Redis 1.92.0 的 `resp3::parse` 可在等待更多字节前交付部分节点。r1 的 `generic_response` 在 `on_node` 就把它们追加到共享向量。前一条完成唤醒 `receive()` 时，清空向量会同时丢弃下一条的前缀。后续节点失去根节点，导致同一条合法提示两次被判非法。同一响应容器进入错误状态也会影响同批其他提示。

改用 `boost_redis_adapt(PushBuffer&)`。订阅 strand 上，`on_init` 仅在新响应开始时重置 `current`，`on_node` 按节点计数，最多保存四个节点且每个值最多复制 19 字节，不保留指向读取缓冲的视图。越界响应仍解析到结尾，由原 `consume` 拒绝。只有 `on_done` 会把整条响应移入 `ready`。接收回调仅处理并清空 `ready`，错误按单条响应计数。此路径不需要对 `generic_flat_response` 做前缀删除。

协议、提交后发布条件、周期同步及发布队列不变。Redis 仍只提供提示。断线期间错过的通知由原同步机制兜底。

## 其余意见

|编号|答复与剩余边界|
|---|---|
|R1|保留默认 TSan 的实际结果，单列进程级 `setarch x86_64 -R` 诊断。未改系统 ASLR。详见[本轮实测](../testing/M07.md#r2-开发者实测)。|
|R2|保留串行发布、500 毫秒超时、256 个等待 uid 和目录线性快照。离线时仅等待队列逐项超时就可能耗时约 128 秒。会话预算仍约束写入，合并、索引及发布策略留待 M11 根据测量评估。|
|R3|本轮仅同机双节点、私有 Unix 套接字和专用 MySQL。跨机、TLS/ACL、Nginx、掉电、M10 联合故障和 M11 长时负载均未验证。|
|O1|未改启动和取消路径。现有 ServerApp 在运行 I/O 线程前启动通知器，发布在途仍有 500 毫秒超时。若以后允许并发启动与停机或需要在 run 提前结束时立即取消发布，应另补生命周期用例。|
|O2|采纳重订阅断言，B、C 两节点均要求 `subscriptions >= 2`。手测脚本保留 Debug 默认路径。各预设的 CTest 直接传入对应构建目标，无需更改部署配置。|

复审请结合[第 2 轮交接](M07-handoff.md)和[手册中的命令与结果](../testing/M07.md#r2-开发者实测)，同时核对基线到新候选的完整差异和 r1 之后的增量。
