# 11　面试知识库

先从任务卡中的问题做预习。agy 最终 PASS 后按 [知识库规范](guide.md) 生成技术文档与面试复习资料，把两个实际文件链接加入下表或模块索引，标记 PASS 候选。本人反馈另保存。

## 已完成审核的模块资料

|模块|PASS 候选（完整哈希）|审核报告|学习文档|面试资料|
|---|---|---|---|---|
|M00|`506810554c2262e7a82e97b040cca39fc46945d5`|[M00-r1.md](../review/M00-r1.md)|[M00 技术文档](M00.md)|[M00 面试资料](M00-interview.md)|
|M01|`9abb886130e47257eab695a9e718894089839665`|[M01-r1.md](../review/M01-r1.md)|[M01 技术文档](M01.md)|[M01 面试资料](M01-interview.md)|
|M02|`d20d0e3fe7fe9c235a911e7553ce81259417c6f1`|[M02-r1.md](../review/M02-r1.md)|[M02 技术文档](M02.md)|[M02 面试资料](M02-interview.md)|
|M03|`c2e0b6581dfc3befd898ae6cf238eacf9bf12aad`|[M03-r1.md](../review/M03-r1.md)|[M03 技术文档](M03.md)|[M03 面试资料](M03-interview.md)|
|M04|`16e8d48aba03836cb2296ced57485c0b2195eae7`|[M04-r2.md](../review/M04-r2.md)|[M04 技术文档](M04.md)|[M04 面试资料](M04-interview.md)|
|M05|`d8b5a77ca090bb99381461518503d194a492e408`|[M05-r1.md](../review/M05-r1.md)|[M05 技术文档](M05.md)|[M05 面试资料](M05-interview.md)|
|M06|`925b5470123e7442b1df474b9db1e06198c31b6c`|[M06-r1.md](../review/M06-r1.md)|[M06 技术文档](M06.md)|[M06 面试资料](M06-interview.md)|
|M07|`cc5c123aa960a4fbf6c768bcc44ac225122b255e`|[M07-r2.md](../review/M07-r2.md)|[M07 技术文档](M07.md)|[M07 面试资料](M07-interview.md)|
|M08|`b16fcaebac4c1075e85a49a4ff5b6536206e1183`|[M08-r2.md](../review/M08-r2.md)|[M08 技术文档](M08.md)|[M08 面试资料](M08-interview.md)|
|M09|`ccc14ec25c28324934a73fa540858c54bb879bf0`|[M09-r1.md](../review/M09-r1.md)|[M09 技术文档](M09.md)|[M09 面试资料](M09-interview.md)|
|M10|`6403356db722f1d2185ec792fa9aff88829aff77`|[M10-r1.md](../review/M10-r1.md)|[M10 技术文档](M10.md)|[M10 面试资料](M10-interview.md)|
|M11|`11ba24bc8e978792608deb15ba1b4ec97908dffc`|[M11-r1.md](../review/M11-r1.md)|[M11 技术文档](M11.md)|[M11 面试资料](M11-interview.md)|

以下是全部模块（M00–M11）的主题检索入口，本人学习反馈另存各模块 `Mxx-personal.md`。

|主题|问题跨度|入口|
|---|---|---|
|构建、ABI、协议|头文件和库、字节序、短读|[M00 任务卡](../modules/M00.md)、[M00 技术](M00.md)、[M00 面试](M00-interview.md)、[M01 任务卡](../modules/M01.md)、[M01 技术](M01.md)、[M01 面试](M01-interview.md)|
|Asio|读写链、strand、对象所有权、限额|[M02 任务卡](../modules/M02.md)、[M02 技术](M02.md)、[M02 面试](M02-interview.md)、[组件](../02-architecture.md)|
|数据库与身份|池、事务、锁、密码计算与会话代次|[M03 任务卡](../modules/M03.md)、[M03 技术](M03.md)、[M03 面试](M03-interview.md)、[M04 任务卡](../modules/M04.md)、[M04 技术](M04.md)、[M04 面试](M04-interview.md)|
|投递|确认边界、重试、序号与分页|[M05 任务卡](../modules/M05.md)、[M05 技术](M05.md)、[M05 面试](M05-interview.md)、[M06 任务卡](../modules/M06.md)、[M06 技术](M06.md)、[M06 面试](M06-interview.md)、[示范笔记](example.md)|
|集群|提示丢失、定期补拉与广播成本|[M07 任务卡](../modules/M07.md)、[M07 技术](M07.md)、[M07 面试](M07-interview.md)|
|关系与扇出|权限、双向关系、锁顺序与群成员快照|[M08 任务卡](../modules/M08.md)、[M08 技术](M08.md)、[M08 面试](M08-interview.md)、[M09 任务卡](../modules/M09.md)、[M09 技术](M09.md)、[M09 面试](M09-interview.md)|
|工程证据|进程退出、P99、故障边界|[M10 任务卡](../modules/M10.md)、[M10 技术](M10.md)、[M10 面试](M10-interview.md)、[M11 任务卡](../modules/M11.md)、[M11 技术](M11.md)、[M11 面试](M11-interview.md)|

## 每个模块要会的四件事

1. 能从入口指到结果，说明每次回调在哪个执行器，以及谁保证对象活着。
2. 能改变一个条件，让旧设计失败，再指出新设计的边界。
3. 能手写一段关键代码或 SQL，并解释为何没有采用另一种方案。
4. 能从实测报告里找到证据，分清由自己设计、自己复测、Codex 实现和 agy 发现的内容。

当日写 90 秒复述，第三天遮住答案重画时序，第七天由助手一次一题追问。面试前按“问题—约束—方案—证据—限制”复习。简历要等真实运行后再写，不把估算、目标数字或 AI 建议当作成果。

## 追问路线

- 网络方向先问 strand 的保证，再问异步写缓冲区何时释放，最后让你手写一个关闭后迟到的回调。
- 数据方向先问唯一键，再问提交结果未知，最后要求用两个 SQL 会话演示自增 ID 跳读。
- 集群方向先问 Redis 掉线，再问空同步成本，最后追问为什么消息发件箱仍不能替代收件箱。
- 项目深度先问改进前的实际问题，再问亲手验证过的反例，最后追问一次测量未达到预期时做了什么。
