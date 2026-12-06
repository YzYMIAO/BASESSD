# 存储主控设计问答（学习题单 + 面试补强卷）

> **用途**：用问题驱动阅读设计文档；第一部分是阅读题单，第二部分是面向面试的分层解答。
> 先自己答，再看「简答」核对，最后读「展开」补层次。
>
> **性质**：这是学习材料，不是设计文档。第一部分只给问题、阅读定位与判据；第二部分的答案
> 是面试口径，项目相关结论必须回到本仓文档、代码与实测证据核对。
>
> **配套阅读**：
> - `docs/design/storage_controller_design.md`：主控设计要点手册（知识参照，不是本仓契约）
> - `docs/design/controller_target_features.md`：主控 SoC 功能块、FTL 功能块、ADR 与主流对照
> - `docs/design/ftl_design.md`、`docs/design/fc_nand_design.md`、`docs/design/hil_design.md`：本仓三层设计
> - `docs/architecture.md`、`docs/hardware_contract.md`：软件分层与当前平台
> - `docs/glossary.md`：术语与中英对照

## 怎么用

1. **先答后读**：看到题先合上文档，用 3~5 句话写出你的预测；答不出再读。
2. **每题给定位**：答案必须能落到 `docs/...` 的章节；只说结论、不给依据，按未答处理。
3. **取舍题四问**：主流怎么做 + 出处、本仓怎么做、代价是什么、什么条件下会重估。
4. **反例题给负例**：能构造一个必然让断言 / 判据失败的场景，才算真懂。
5. **卡住就标记**：题号旁写 `?`，汇总后统一讨论；不要用「大概」「应该是」糊过去。

## 问题类型

| 类型 | 你要做到 | 判据 |
|---|---|---|
| 概念 | 用一句话说清机制，并能画出数据流 / 状态转移 | 不看文档能复述 |
| 取舍 | 说出主流做法、备选方案、代价、本仓选择 | 能引出出处，不把本仓现状当行业标准 |
| 反例 | 构造失败场景，说明哪条判据会失败、如何观测 | 有可复现负例，不靠「跑通」证明 |
| 迁移 | 换接口 / 平台 / 器件后，判断哪些变、哪些不变 | 能划出稳定契约与易变实现 |

## 自评等级

| 等级 | 含义 |
|---|---|
| L1 复述 | 能说出机制与关键术语 |
| L2 比较 | 能说出主流做法、备选与代价 |
| L3 设计 | 换一组约束仍能给出方案与失败模式 |
| L4 证伪 | 能给出负例、证据判据与回归方式 |

## 推荐路径

| 轮次 | 主题 | 主读 | 完成后应能 |
|---:|---|---|---|
| 0 | 全景与定位 | `storage_controller_design.md` §〇/§一、`architecture.md` | 画出 HIL/FTL/FC/DRAM 四层图，说清三条主线 |
| 1 | NAND 器件与协议 | `storage_controller_design.md` §二/§三、`hardware_contract.md` | 解释一次页读与并行来源 |
| 2 | FC 层 | `storage_controller_design.md` §四、`fc_nand_design.md` | 讲清一条命令从 FTL 到 NAND 总线 |
| 3 | FTL 映射与元数据 | `ftl_design.md` §1~§3.9 | 讲清一次读写如何改映射、如何落盘 |
| 4 | GC / WL / 坏块 / 读恢复 | `ftl_design.md` §3.9~§3.13 | 解释空间回收、磨损与坏块处理 |
| 5 | HIL / 主机接口 | `storage_controller_design.md` §六、`hil_design.md` | 讲清主机请求如何拆分与完成 |
| 6 | 调度与 QoS | `storage_controller_design.md` §七、`ftl_design.md` §3.4 | 解释前台保护、后台配额与尾延迟 |
| 7 | 端到端可靠性 | `storage_controller_design.md` §八、`ftl_design.md` §8.C、`fc_nand_design.md` §8.C | 画出保护链并构造静默失效负例 |
| 8 | 取舍复盘与迁移 | `controller_target_features.md` §8/§9、`fc_nand_design.md` §6.2/§6.3 | 做一次设计评审或接口迁移方案 |

## 题单

> 优先级：★ 核心必答；☆ 进阶 / 选答。

### 第 0 轮：全景与定位

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 0.1 | 主控对主机隐藏了哪三件事？如果分别缺失，主机侧会看到什么现象？ | `docs/design/storage_controller_design.md` §1.1 | 概念 | ★ |
| 0.2 | 「翻译机 + 调度器 + 可靠性引擎 + 映射管理器」分别主要由哪层承担？边界画在哪？ | 同上 §〇；`docs/architecture.md` | 概念 | ★ |
| 0.3 | 数据面、控制面、可靠性面三条主线分别贯穿哪些模块？各举一条本仓的完整路径。 | 同上 §1.3；`docs/design/ftl_design.md` §1.4/§1.5 | 概念 | ★ |
| 0.4 | 主控固件与应用 / OS 编程最大的思维差异是什么？为什么「阻塞等待」在这里不可接受？ | `docs/design/storage_controller_design.md` §1.4 | 概念 | ☆ |
| 0.5 | NVMe、SATA AHCI、eMMC CMDQ、UFS 的提交—完成骨架有哪些共性？差异在哪一层？ | 同上 §1.2/§6.2；`docs/design/controller_target_features.md` §2/§3.3 | 概念 | ★ |
| 0.6 | 消费级、企业级、移动、嵌入式的需求差异如何映射到架构选择？本仓属于哪一类？ | 同上 §九；`docs/design/controller_target_features.md` §5/§6.1 | 取舍 | ★ |
| 0.7 | 本仓选择 DRAM-less 是平台限制还是主动取舍？它分别给 FTL、HIL、FC 带来什么约束？ | `docs/design/controller_target_features.md` §6.2/§6.3；`docs/design/ftl_design.md` §1.2/§1.6 | 取舍 | ★ |

### 第 1 轮：NAND 器件与协议

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 1.1 | 从 channel → CE → LUN → plane → block → page → CW，哪些层级可独立并行？哪些操作必须串行？ | `docs/design/storage_controller_design.md` §2.2；`docs/design/fc_nand_design.md` §2.1 | 概念 | ★ |
| 1.2 | 读、编程、擦除的物理机制与不对称性，如何决定 FTL 的写路径与垃圾回收（GC）设计？ | `docs/design/storage_controller_design.md` §2.3 | 概念 | ★ |
| 1.3 | 一次页读在总线上经过哪些阶段？tR 期间 FC / FTL 可以做什么？ | 同上 §3.3；`docs/design/fc_nand_design.md` §3.8/§4.2 | 概念 | ★ |
| 1.4 | ECC 与器件的契约是什么？为什么原始误码率要压到 1e-15 级别？ECC 失败后还有哪些层？ | `docs/design/storage_controller_design.md` §3.6/§八 | 概念 | ★ |
| 1.5 | ONFI 与 Toggle 的区别是什么？命令集与时序中哪些必须查原文，不能只看二传手？ | 同上 §3.1/§3.2；规则 R12 | 概念 | ☆ |
| 1.6 | multi-plane 为什么能提升带宽？地址、命令、状态各有哪些额外约束？ | `docs/design/fc_nand_design.md` §3.12；`docs/design/storage_controller_design.md` §3.4 | 取舍 | ★ |
| 1.7 | cache read / cache program 解决什么问题？本仓为什么「受限」使用？ | `docs/design/ftl_design.md` §3.16；`docs/design/controller_target_features.md` ADR-15 | 取舍 | ★ |
| 1.8 | 读干扰、保持性、磨损、坏块四类可靠性问题，分别由哪一层缓解？ | `docs/design/storage_controller_design.md` §2.4/§八 | 概念 | ★ |
| 1.9 | 时序模式（timing mode）改变什么？主控如何选择并验证它？ | `docs/design/fc_nand_design.md` §3.14 | 概念 | ☆ |

### 第 2 轮：FC 层（闪存通道控制器）

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 2.1 | FC 的职责边界是什么？哪些事必须由硬件或软 FC 做，哪些留给 FTL？ | `docs/design/storage_controller_design.md` §4.1；`docs/design/fc_nand_design.md` §1.2/§6.2 | 概念 | ★ |
| 2.2 | 三套地址 LBA / PBA / PAA 各属于谁？为什么不能混用？跨边界只允许在哪里转换？ | `docs/design/fc_nand_design.md` §2.2/§2.3；`docs/design/ftl_design.md` §2.4 | 概念 | ★ |
| 2.3 | 一个 CW 里 META / CRC / USER / ECC parity 如何布局？为什么这个布局决定了很多上层设计？ | `docs/design/fc_nand_design.md` §2.4/§2.5 | 概念 | ★ |
| 2.4 | 描述符链执行模型如何表达「读哪些 CW、写到哪里、完成后通知谁」？ | `docs/design/storage_controller_design.md` §4.3；`docs/design/fc_nand_design.md` §3.3/§3.5 | 概念 | ★ |
| 2.5 | 命令、描述符、数据缓冲分别归谁？为什么「池满」不能作为正确性判据？ | `docs/design/fc_nand_design.md` §3.2；规则 C12 | 取舍 | ☆ |
| 2.6 | 队列 + 门铃 + 完成这套骨架在 FC 内部如何体现？与 HIL 的队列有何不同？ | `docs/design/storage_controller_design.md` §6.2；`docs/design/fc_nand_design.md` §3.4/§3.5 | 概念 | ★ |
| 2.7 | 数据路径上 ECC 编解码、加扰、CRC 的先后顺序是什么？各自防什么错误？ | 同上 §4.4~§4.6；`docs/design/fc_nand_design.md` §3.6 | 概念 | ★ |
| 2.8 | DMA 与 PIO 的取舍是什么？换平台时哪部分必须重写？ | `docs/design/storage_controller_design.md` §4.7；`docs/design/fc_nand_design.md` §3.9 | 取舍 | ☆ |
| 2.9 | NAND UOP 引擎与 FMC 后端如何分工？软件 FC 与真实硬件 FC 的对应关系是什么？ | `docs/design/fc_nand_design.md` §3.8/§3.9/§6.3 | 概念 | ☆ |
| 2.10 | FC 层最容易出现的两类静默失效是什么？各举一个本仓的守卫或证据判据。 | `docs/design/fc_nand_design.md` §8.C；`CLAUDE.md` §三 | 反例 | ★ |

### 第 3 轮：FTL 映射与元数据

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 3.1 | 为什么需要 FTL？如果 NAND 可以原地覆写，FTL 还需要保留哪些功能？ | `docs/design/ftl_design.md` §1.1 | 概念 | ★ |
| 3.2 | 映射粒度有哪些主流方案（块级、页级、混合、CW 级）？本仓为什么选 CW 级页映射？代价是什么？ | 同上 §1.6；`docs/design/controller_target_features.md` ADR-1 | 取舍 | ★ |
| 3.3 | L2P 表放 DRAM、放 NAND、还是用主机内存缓冲（HMB）？DRAM-less 的 region cache 如何工作？ | 同上 §1.2/§3.5；`docs/design/controller_target_features.md` ADR-2 | 取舍 | ★ |
| 3.4 | L2P cache 命中、未命中、脏行回写的完整路径是什么？CLOCK 替换为什么适合本仓？ | 同上 §3.5/§4.6；ADR-5 | 概念 | ★ |
| 3.5 | 元数据目录为什么把 append 与 commit 分离？live 位图解决什么问题？启动时如何 lookup？ | 同上 §3.6 | 概念 | ★ |
| 3.6 | Journal 与 Checkpoint 各解决什么问题？为什么是「全量快照 + 增量日志」？截断顺序为什么重要？ | 同上 §3.7/§3.8 | 取舍 | ★ |
| 3.7 | 「先编程后映射」（program-before-map）保证了什么？哪些顺序反了会丢数据？ | 同上 §3.7/§3.14 | 反例 | ★ |
| 3.8 | 掉电恢复如何重建 L2P？Checkpoint、Journal、全盘扫描各在什么时候使用？ | 同上 §3.14/§4.3 | 概念 | ★ |
| 3.9 | 分配器、BST、Super Block 如何配合？Free / OP / Spare / Closed 为什么分池？三级水位如何影响 GC？ | 同上 §3.9；ADR-6/ADR-9 | 概念 | ★ |
| 3.10 | PBA 与 PAA 为什么只允许在单一漏斗转换？现场手写位操作会出什么问题？ | 同上 §2.4；规则 C9 | 反例 | ☆ |
| 3.11 | 介质布局版本不匹配时如何处理？为什么不能「兼容着用」？ | 同上 §2.5/§4.1 | 取舍 | ☆ |

### 第 4 轮：GC、磨损均衡、坏块与读恢复

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 4.1 | GC 的触发条件、受害者选择、有效页迁移、回收收益如何计算？ | `docs/design/ftl_design.md` §3.12 | 概念 | ★ |
| 4.2 | 写放大（WAF）的定义与来源是什么？预留空间（OP）为什么能降低 WAF？10% OP 的取舍是什么？ | `docs/design/storage_controller_design.md` §5.8；`docs/design/controller_target_features.md` ADR-8 | 取舍 | ★ |
| 4.3 | 动态磨损均衡与静态磨损均衡的区别是什么？本仓何时搬移冷数据？ | `docs/design/ftl_design.md` §3.11；ADR-7 | 概念 | ☆ |
| 4.4 | 出厂坏块、运行期坏块、Block Sparing 各在何时介入？坏块表（BBT）如何持久化？ | 同上 §3.10；ADR-11 | 概念 | ★ |
| 4.5 | 读恢复如何分级（重读、阈值调整、标坏、搬移）？顺序为什么这样排？预测性失效分析何时触发？ | 同上 §3.13 | 概念 | ★ |
| 4.6 | 「块状态 FREE 会说谎」是什么意思？为什么选块必须以数组为准？还有哪些状态字段不可信？ | 同上 §5.5；`CLAUDE.md` §四 | 反例 | ☆ |
| 4.7 | GC 与前台 IO 如何协同？must-run 与工作量配额各解决什么问题？最坏读延迟如何被保护？ | 同上 §3.4；ADR-16；`docs/design/storage_controller_design.md` §7.6 | 取舍 | ★ |

### 第 5 轮：HIL 与主机接口

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 5.1 | HIL 做什么、不做什么？为什么请求切分放在 HIL 而不是 FTL？ | `docs/design/hil_design.md` §1.3/§1.5 | 取舍 | ★ |
| 5.2 | 请求对象、组提交、pending 槽、op tag 是什么关系？一条 READ 如何拆成子请求并聚合完成？ | 同上 §3/§4.3/§5.1 | 概念 | ★ |
| 5.3 | 三级完成链是什么？每一级在什么条件下推进？为什么提交与完成必须解耦？ | 同上 §7.0/§5 | 概念 | ★ |
| 5.4 | 易失写缓存（VWC）的语义：早回执、读覆盖、FLUSH 撤销各解决什么？掉电时哪些数据可能丢？FUA 如何处理？ | 同上 §6.6/§5.4 | 取舍 | ★ |
| 5.5 | USB MSC 的 BOT 为什么只能单命令？这对队列深度和性能意味着什么？接 NVMe 时扩展点在哪？ | 同上 §6.3/§9.4；`docs/design/storage_controller_design.md` §6.2 | 取舍 | ★ |
| 5.6 | 两级超时与拔出 / 复位：资源如何回收？为什么需要会话代次？ | 同上 §8.4/§6.7 | 概念 | ☆ |
| 5.7 | 中断与轮询如何取舍？数据面为什么常选轮询？本仓主循环如何推进？ | `docs/design/storage_controller_design.md` §6.5；`docs/design/hil_design.md` §2.4 | 取舍 | ☆ |
| 5.8 | 主机背压「三态返回、不内部排队」的取舍是什么？什么条件下应该排队？ | `docs/design/hil_design.md` §9.2；ADR-14 | 取舍 | ☆ |

### 第 6 轮：调度与 QoS

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 6.1 | 主控为什么需要调度？没有调度会出现哪些问题？ | `docs/design/storage_controller_design.md` §7.1/§7.2 | 概念 | ★ |
| 6.2 | 仲裁算法谱系（FIFO、轮询、加权、截止时间）各自适合什么场景？本仓调度器属于哪一类？ | 同上 §7.3；`docs/design/ftl_design.md` §3.4 | 取舍 | ★ |
| 6.3 | 读饥饿为什么重要？本仓靠什么机制避免 GC / 写把读饿死？ | 同上 §7.4；`docs/design/ftl_design.md` §3.4 | 反例 | ★ |
| 6.4 | 队列深度与并发的区别是什么？队列深度提高后瓶颈会转移到哪里？ | 同上 §7.5 | 概念 | ☆ |
| 6.5 | 前台 IO 与后台 GC / WL 协同：配额、must-run、credit 的职责边界是什么？ | `docs/design/ftl_design.md` §3.4；ADR-16 | 取舍 | ★ |
| 6.6 | 尾延迟从哪些地方来？如何用设计手段压低尾延迟？ | `docs/design/storage_controller_design.md` §7.2/§7.6 | 取舍 | ☆ |

### 第 7 轮：端到端可靠性

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 7.1 | 端到端保护链包含哪些层？每一层防的是「静默数据损坏」还是「可检测错误」？ | `docs/design/storage_controller_design.md` §八；`docs/design/ftl_design.md` §8.C | 概念 | ★ |
| 7.2 | ECC、CRC、RAID、副本、端到端 CRC 的区别与适用边界是什么？RAID 能否替代 ECC？ | 同上 §8.2；`docs/design/fc_nand_design.md` §3.6 | 取舍 | ★ |
| 7.3 | 什么是静默失效？为什么「跑通、零告警、断言全绿」不能证明功能生效？ | `CLAUDE.md` §3.2；`docs/design/ftl_design.md` §8.C；`docs/design/fc_nand_design.md` §8.C | 反例 | ★ |
| 7.4 | 掉电保护（PLP）通常怎么做？本仓没有掉电电容时靠什么保证一致性？ | `docs/design/controller_target_features.md` §3.11；`docs/design/ftl_design.md` §3.14 | 取舍 | ★ |
| 7.5 | 错误处理阶梯：可纠错、不可纠错、介质坏、映射坏分别如何降级？主机看到什么？ | `docs/design/storage_controller_design.md` §8.3；`docs/design/hil_design.md` §8.2 | 概念 | ★ |
| 7.6 | telemetry / SMART 应观测哪些量？如何从 ECC 趋势判断介质退化？ | `docs/design/controller_target_features.md` §3.13/§4.15 | 概念 | ☆ |

### 第 8 轮：取舍复盘与迁移

| 编号 | 问题 | 读哪里 | 类型 | 优先级 |
|---|---|---|---|---|
| 8.1 | ADR-1~18 中哪三条最接近行业主流？哪三条是「本仓自拟」或「平台受限」？ | `docs/design/controller_target_features.md` §8 | 取舍 | ★ |
| 8.2 | 软件 FC 与真实硬件 FC 的接口判据是什么？哪些字段必须跨入硬件？ | `docs/design/fc_nand_design.md` §6.2 | 取舍 | ★ |
| 8.3 | 本仓与真实主控的差距中，哪些是平台限制，哪些是设计缺口？ | `docs/design/controller_target_features.md` §6.2/§6.3 | 取舍 | ★ |
| 8.4 | 如果换成 NVMe 主机接口，HIL、FTL、FC 各需要改什么？哪些层可以不变？ | `docs/design/hil_design.md` §9.4；`docs/design/storage_controller_design.md` §6.2 | 迁移 | ★ |
| 8.5 | 如果换成 TLC 且容量更大，哪些 FTL 设计需要重估？ | `docs/design/controller_target_features.md` §5；`docs/design/ftl_design.md` §7 | 迁移 | ☆ |
| 8.6 | 如果让你评审一个新主控设计，你会按什么 checklist 提问？ | `docs/design/storage_controller_design.md` §十一 | 迁移 | ★ |
| 8.7 | 用本仓一个具体风险或缺陷说明「判据没有区分力」，并构造一个负例。 | `docs/design/known_open_items.md`；规则 C7/C8 | 反例 | ★ |
| 8.8 | 用 5 分钟讲清「一条写请求从主机到 NAND 再回来」，列出必经的 10 个关键决策点。 | `docs/design/ftl_design.md` §4.5；`docs/design/hil_design.md` §7.2；`docs/design/fc_nand_design.md` §4.2 | 综合 | ★ |

## 第一部分答案记录

> 每题答完追加一行。答案只写关键词与判断，不抄文档；「对照结论」写 对 / 半对 / 错，
> 并给文档 `§`；答错的题在「待追问」写清缺口。

| 轮次 | 题号 | 我的答案（关键词） | 对照结论 | 自评 | 待追问 |
|---:|---|---|---|---|---|
| 0 | 0.1 |  |  |  |  |
| 0 | 0.2 |  |  |  |  |
| 0 | 0.3 |  |  |  |  |
| 1 | 1.1 |  |  |  |  |
| 1 | 1.2 |  |  |  |  |
| 1 | 1.3 |  |  |  |  |

## 第二部分：面试补强卷（含分层解答）

> **用法**：遮住答案先自答；再看「简答」核对；最后读「展开」和「追问」。
> 项目题（C 卷）必须能落到本仓文档、代码或实测证据；未上板就写未上板。
> 协议题以规范原文为准（ONFI、NVMe、T10 SBC、MT29F4G08 datasheet）；本卷给的是面试口径，
> 不是规范替代品。

**目录**：
- 卷 A 基础与协议（A1~A30）：NAND 物理、ONFI、ECC/CRC、NVMe/SATA/eMMC/UFS、可靠性概念。
- 卷 B 定量与设计（B1~B20）：表大小、带宽、WAF、Little's law、GC/掉电/PLP、设计题。
- 卷 C 项目与调试（C1~C20）：项目介绍、故障排查、测试证据、行为面。

**面试前冲刺**：
- 第 1 天：卷 A + 项目 2 分钟介绍；每道题能说「一句话 + 三点展开」。
- 第 2 天：卷 B 的 B1~B9 + 项目 3 个 STAR 故事（bug、掉电、性能）。
- 第 3 天：卷 C + 3 场模拟（快问快答 / 项目深挖 / 设计题）。

**年代 / 来源标签**：
- **【稳定基础】** 多年不变的机制：队列/门铃/完成、L2P/GC/WL/BBT、ECC/CRC、journal/checkpoint。
- **【当前主流】** 2026 年常见形态：NVMe 2.x、PCIe 5/6、LDPC、3D TLC/QLC、ONFI 5.x/Toggle 5.x、
  UFS 4.x、USB4、ZNS/FDP/HMB、PLP。
- **【本仓 / 旧平台】** BOT、异步 ONFI mode 5、BCH t=4、4Gb SLC、单通道、软件 FC。

**2026 主流快照（面试时先对齐）**：
- 主机接口：NVMe 2.x over PCIe 5/6 是数据中心/高端客户端主流；SATA/AHCI 退居遗留/工业；
  USB 外置盘以 UASP 为主，BOT 只作兼容；移动 UFS 4.x，eMMC 5.1 仍在嵌入式。
- NAND：3D TLC 是容量主流，QLC 偏读密集；SLC/MLC 多用于缓存/工业；高速接口用
  NV-DDR/NV-LPDDR 同步模式 + 训练，不再只是异步 mode 5。
- ECC：LDPC 硬/软判决是主流；BCH 只在低成本/legacy/部分 SLC 场景。
- FTL：页级映射 + DRAM/DRAM-less/HMB；ZNS/FDP 是降低 WAF 的方向；multi-stream 采用有限。
- 可靠性：企业级用 PLP；消费级常无 PLP、保留 VWC；PFA、read scrub、LDPC 软解码是常规手段。
- 安全/管理：Secure Boot、TCG Opal、telemetry/SMART；企业级还有 SR-IOV、multi-path。

> 本卷里的本仓数字/选型只作证据，不作为行业标准；回答时先说主流，再说本仓差异和代价。

### 卷 A：基础与协议

#### A1. NAND 为什么不能原地覆写？

**简答**：NAND 编程只能把 bit 由 1 写成 0，擦除只能按块把整块恢复为 1；改一页必须先擦整块，
所以只能“写新页 + 改映射”。

**展开**：
- 读单位是页，编程单位是页，擦除单位是块；页不能原地覆盖。
- 异地更新：写新页到新 PBA，再改 L2P；旧页变无效，等待 GC 回收。
- 由此导出 FTL 的映射、GC、WL、OP；写放大是这套机制的代价。
- 与磁盘不同：磁盘可以原地覆写，NAND 的“写前擦除 + 擦除粒度大于写粒度”是 FTL 存在的根本原因。

**追问**：为什么擦除单位大于编程单位？块里还有其他有效页时怎么回收？

#### A2. SLC、MLC、TLC、QLC 有什么区别？

**简答**：每个 cell 存 1、2、3、4 bit，电压级数分别为 2、4、8、16；越密越便宜、越慢、
越易错、寿命越低。

**展开**：
- 读用多个参考电压区分 level；TLC/QLC 需要 read retry、软判决 LDPC。
- 编程更慢、P/E 更低；QLC 更适合读密集，随机写和寿命压力大。
- 主控对策：更强 ECC、SLC cache、GC/WL、PFA、读 scrub、温度管理。
- **当前主流容量介质是 TLC/QLC**；SLC/MLC 多用于工业、缓存或特殊场景，不是主流容量形态。
- 本仓是 SLC 器件（旧平台），BCH t=4 够用；换 TLC 必须重估 ECC、读恢复和性能。

**追问**：TLC 的 LSB/CSB/MSB 页为什么可能一起损坏？QLC 为什么不适合随机写？

#### A3. 什么是 paired page？

**简答**：一个 wordline 的多个逻辑页共享同一批 cell；写上层页会扰动下层页的阈值，
掉电可能把下层页一起写坏。

**展开**：
- MLC 分 lower/upper；TLC 分 LSB/CSB/MSB；编程顺序通常从低页到高页。
- paired-page corruption：上层页编程中断，下层页可能不可读。
- 主控对策：掉电恢复时检查/重写配对页；映射日志先落盘；关键元数据避免高风险顺序。
- 面试常问：为什么不能简单按页追加写？因为页间有物理耦合。

**追问**：TLC 写一个 wordline 的顺序是什么？掉电后怎么判断下层页是否可靠？

#### A4. program disturb、read disturb、retention、erase disturb 分别是什么？

**简答**：program disturb 是编程邻页时对本页的干扰；read disturb 是读操作累积的干扰；
retention 是电荷随时间/温度泄漏；erase disturb 是擦除对邻块的干扰。

**展开**：
- program disturb：编程高压影响同 wordline/邻 wordline；用 ISPP、编程顺序、verify 缓解。
- read disturb：读次数到阈值后搬移/scrub；patrol read；PFA。
- retention：高温加速；ECC/scrub/refresh；企业级要做温度与寿命预算。
- 主控对策：read count、ECC 趋势、PFA、GC 选择、温度补偿。
- **3D NAND 下这些机制仍存在**，但主导因素和缓解手段会变：wordline/string 结构、
  program suspend/resume、read scrub、LDPC 软判决更常见；不能照搬平面 NAND 的参数。

**追问**：读干扰为什么和读次数相关？PFA 用什么指标触发？

#### A5. ONFI 一次页读的完整命令序列是什么？

**简答**：`00h` + 5 个地址周期（2 列 + 3 行）→ `30h` → 等 R/B# 或轮询状态 →
用 RE# 读出页数据。

**展开**：
- 列地址选页内字节，行地址选 page/block/plane；本器件是 2 KiB 页 + 64 B spare。
- `70h` 读状态：bit6 READY、bit0 FAIL；cache 模式还要看 ARDY/FAILC。
- `31h` 是 cache read，`3Fh` 结束；`05h/E0h` 是 random data read。
- 命令序列在 ONFI 各代基本稳定；**高速接口已经转向 NV-DDR/NV-LPDDR 同步模式**，
  需要读/写训练、时序校准，不再是纯异步 mode。
- 命令码与时序以 ONFI/MT29F4G08 datasheet 为准；本仓 `include/nand/onfi_1_0.h` 是本地映射。

**追问**：为什么地址要分列/行？tR 期间总线能做什么？

#### A6. `70h` 状态字节的位怎么解释？

**简答**：bit6 READY、bit0 FAIL；cache program 还要看 bit5 ARDY 和 bit1 FAILC；
bit7 是 WP# 状态。

**展开**：
- READY=1 表示内部操作完成；FAIL=1 表示上一操作失败。
- FAILC 是“上一页 cache program”的失败；只看 FAIL 会把中间页失败静默当成成功。
- ARDY 表示所有内部操作完成（cache 模式）。
- 轮询状态比只等 R/B# 更完整；R/B# 只表示 ready/busy。

**追问**：FAIL=0 但 FAILC=1 怎么处理？为什么 cache program 需要额外状态位？

#### A7. ONFI 地址周期怎么组织？

**简答**：列地址 2 周期选页内偏移，行地址 3 周期选 page/block/plane；多周期是因为地址位宽
超过总线位宽。

**展开**：
- ONFI 用 CLE/ALE 区分命令/地址；地址在 I/O 总线上分多次锁存。
- 本器件：列 12 bit（2 周期），行 6 bit page + 11 bit block + plane bit（3 周期）。
- 地址顺序和位序必须按 datasheet；写错会静默访问错页。
- 本仓用 PAA 具名字段 + 单一转换漏斗，避免手写位操作。

**追问**：PAA 和 PBA 为什么字段序不同？plane 位在行地址的哪里？

#### A8. 什么是 NAND timing mode？

**简答**：ONFI 异步 timing mode 0~5 规定 tRC、tREA、tWP 等 AC 参数；mode 越高越快，
但对电压和板级余量要求越高。

**展开**：
- 这是**【本仓/旧平台】的异步口径**：mode 5 最快，3.3 V only（本器件 datasheet Table 29/31）；
  1.8 V 对应 mode 4。
- 当前主流高带宽 NAND 用 **NV-DDR/NV-LPDDR 同步接口**，I/O 速率到 1.2~2.4 GT/s 量级，
  需要读/写训练和时序校准；异步 mode 5 不是主流性能形态。
- 主控把 ONFI 参数换算成 FMC PCC 的 Setup/Wait/Hold/HiZ。
- 启动先用保守 mode 0，FTL 启动/恢复完成后再切 mode 5；失败回滚。
- 时序余量不足的表征可能是地址/擦除命令失败，不是编译错误。

**追问**：为什么启动阶段不直接用高速？怎么验证 mode 5 真的生效？

#### A9. ECC 的纠错能力怎么表示？BCH 和 LDPC 有什么区别？

**简答**：BCH(m=13,t=4) 的母码码长 8191 bit、每个 520 B 码字最多纠 4 bit；LDPC 用软判决，
纠错更强、码率更高，但实现更复杂。

**展开**：
- 本仓实际用的是**缩短码**：数据 520 B = 4160 bit，远小于母码 8191 bit；面试要说清
  “m=13 是域大小，不是实际码字长度”。
- BCH 是代数码，适合确定性解码；t 越大 parity 越多、延迟越高。
- LDPC 在 TLC/QLC 的高 RBER 下更有效，需要软读/多次读。
- **主流消费/企业级 SSD 早已转向 LDPC**（硬判决/软判决）；BCH t=4 只适合低成本、
  legacy 或部分 SLC 场景，不能当行业标准讲。
- ECC 失败后还有 read retry、RAID、重读/搬移；ECC 不是唯一防线。
- 本仓软件 BCH t=4 是**【本仓/旧平台】选择**；换 TLC 必须换更强 ECC。

**追问**：BCH 的 parity 怎么估？为什么 ECC 会“误纠”？

#### A10. 为什么 NAND 需要加扰（scrambler）？

**简答**：加扰把用户数据白化，避免全 0/全 1 等最坏图案，均衡 cell 电平、降低 program disturb
和相关错误。

**展开**：
- 写路径：META → CRC → 加扰 → ECC；读路径：ECC → 解扰 → CRC → META。
- 种子必须可复现；本仓用 LBA 相关种子，读写一致。
- parity 不参与加扰（它在 ECC 后生成）。
- 加扰不是加密，不提供保密性。

**追问**：为什么全 0 数据对 NAND 不友好？种子丢了会怎样？

#### A11. CRC 在数据路径上防什么？

**简答**：CRC-32 覆盖 512 B 用户数据，检测数据通路错误和 ECC 误纠；CRC 本身由 ECC 保护。

**展开**：
- ECC 纠正随机位错，但有极低概率误纠；CRC 提供第二道判据。
- 本仓 CW：META 4 B + CRC 4 B + USER 512 B + parity 8 B；ECC 覆盖前 520 B。
- CRC 不替代 ECC：CRC 只能检测，不能纠错。
- 端到端 CRC 还可防主机到设备之间的错位/静默损坏。

**追问**：CRC 与 ECC 的分工？为什么 CRC 字段不自我覆盖？

#### A12. RAID 在 SSD 里怎么做？为什么本仓不实现？

**简答**：RAID 在多个 CW/die/plane 间做 XOR 条带，坏一个成员时用其余成员恢复；
它补 ECC 的“整片失效”，不替代 ECC。

**展开**：
- 写要更新 parity，读失败时重建；有额外空间和写放大。
- 企业级常用 die-level RAID；消费级常省略。
- 本仓有代码但 `CONFIG_FC_RAID=0`，未验证，不实现。
- 面试要能说清：RAID 恢复的是“成员丢失”，不是“位错误”。

**追问**：RAID 重建需要什么条件？为什么 parity 更新会带来写放大？

#### A13. NVMe 的 SQ/CQ、doorbell、phase tag 怎么工作？

**简答**：主机在 SQ 写 64 B 命令，按 SQ tail doorbell；控制器取命令执行，把 16 B 完成项
写 CQ 并翻转 phase tag，发中断；主机处理完按 CQ head doorbell。

**展开**：
- Admin queue + 多个 I/O queue；每队列独立 SQ/CQ。
- phase tag 区分“新完成项”，避免 head/tail 竞争。
- doorbell 是 MMIO 寄存器；中断可用 MSI-X，也可轮询。
- 队列深度大、支持多队列是 NVMe 相对 SATA 的核心优势。
- 以上是**【稳定基础】**；NVMe 2.x 的增量包括 I/O Command Set、ZNS/FDP/KV、SR-IOV/multi-path、
  CMB/HMB；PCIe 5/6 提供更高带宽，但队列/门铃/完成骨架不变。

**追问**：phase tag 怎么初始化？为什么 completion 先写内容再翻 phase？

#### A14. PRP 和 SGL 的区别是什么？

**简答**：PRP 用物理页地址（PRP1/PRP2 + PRP list），适合本地 PCIe；SGL 用通用
scatter-gather 表，支持任意长度、keyed SGL 和 metadata，适合 fabrics。

**展开**：
- PRP 要求页对齐（首尾除外），实现简单、开销小。
- SGL 更灵活，可跨不连续缓冲，支持 NVMe-oF。
- 两者都要处理多段、对齐、长度、零长度。
- 面试常问：大 IO 怎么描述？小 IO 用什么？

**追问**：PRP list 页怎么链？SGL 的 keyed 形式解决什么？

#### A15. NVMe 一条读命令的完整流程是什么？

**简答**：主机写 READ 命令到 SQ → 敲 SQ tail doorbell → 控制器取命令、按 PRP/SGL 读 NAND →
写数据到主机内存 → 写 CQ 完成项、翻 phase、发中断 → 主机处理并敲 CQ head doorbell。

**展开**：
- 这套流程是 NVMe 1.x/2.x 共有的**【稳定基础】**；NVMe 2.x 再叠加 ZNS/FDP/KV、
  SR-IOV/multi-path 等命令集扩展。
- 控制器内部还要经过 HIL 解析、FTL 映射、FC 命令链、ECC/CRC。
- 完成状态含 phase tag、status、command id。
- 多队列并行、中断合并、轮询模式影响延迟/吞吐。
- 数据完整性可用端到端 CRC/PI。

**追问**：读完成前控制器要保证什么？中断和轮询怎么选？

#### A16. FUA、FLUSH、DSM/TRIM 分别是什么？

**简答**：FUA 要求本条写落介质后才完成；FLUSH 把易失写缓存刷到介质；DSM/TRIM 告诉设备
哪些 LBA 不再需要。

**展开**：
- FUA 是 per-command 持久性；FLUSH 是批量屏障。
- VWC 下普通写可早回执，FUA/FLUSH 提供持久性点。
- TRIM 让 FTL 标记无效、减少 GC 搬移；不等于安全擦除。
- 具体语义以 NVMe/SBC 规范为准；本仓实现以 HIL 文档与台账为准。

**追问**：掉电时 VWC 里已回执的数据怎么办？TRIM 后读返回什么？

#### A17. SATA/AHCI 的 command list、FIS、PRDT、NCQ 是什么？

**简答**：AHCI 用命令列表（32 项）+ 命令表（CFIS/ACMD/PRDT）描述一条命令，主机置 PxCI，
控制器 DMA 执行，完成后清位并中断；NCQ 用 tag 支持乱序完成。

**展开**：
- FIS 是帧信息结构，承载命令/状态。
- PRDT 描述数据缓冲散列表。
- NCQ 深度通常 32，提升随机 IOPS。
- SATA 是单队列；NVMe 是多队列，这是代际差异。
- **SATA/AHCI 已退居遗留/工业/兼容场景**，数据中心和高端客户端主流是 NVMe；
  面试先讲它作为基础，再主动对比 NVMe 的多队列与低开销。

**追问**：AHCI 的命令表为什么要单独 DMA？NCQ 的 tag 怎么用？

#### A18. eMMC CMDQ 和 UFS MCQ 的共同骨架是什么？

**简答**：两者都是“任务描述符 + 队列 + tag + 完成”：主机把任务放进队列，设备按 tag
执行并回报完成。

**展开**：
- eMMC CMDQ：Task Descriptor List，CMD44/45 提交，最多 32 个任务。
- UFS MCQ：多队列寄存器接口，类似 NVMe 的 SQ/CQ。
- 共同点：提交与完成解耦、支持并发、doorbell/寄存器触发。
- **代际**：eMMC 5.1 仍用于嵌入式/低端；UFS 4.x（含 MCQ）是移动主流；
  两者都不是数据中心形态，别和 NVMe 混讲。
- 差异在总线、协议封装和可靠性特性。

**追问**：为什么移动端也需要命令队列？和 NVMe 的差异在哪？

#### A19. SCSI sense key / ASC 是什么？BOT 和 UAS 有什么区别？

**简答**：sense key 是错误大类，ASC/ASCQ 是具体原因；BOT 是 CBW → data → CSW 的单命令
状态机，UAS 支持带 tag 的排队。

**展开**：
- 常见 sense：MEDIUM ERROR、ILLEGAL REQUEST、ABORTED COMMAND、NOT READY。
- BOT 同一接口同时只有一条命令，QD=1；UAS 用 UPIU/tag/stream 支持并发。
- 本仓 USB 全速 + BOT，所以 host 命令串行、设备内部并行。
- deferred error 是早回执后失败的上报方式。

**追问**：BOT 为什么限制性能？UAS 需要什么硬件/协议支持？

#### A20. 什么是 HMB？

**简答**：HMB 让 DRAM-less NVMe 主控借用主机 DRAM 做 L2P cache/元数据缓冲；它不是本地
DRAM，延迟更高、掉电不保留。

**展开**：
- 主机通过 NVMe 命令分配/释放 HMB 区域。
- 适合放可重建的映射 cache，不适合放唯一副本。
- 需要 host 驱动支持；性能取决于主机内存访问延迟。
- 与 NAND 全表 + SRAM cache 是互补关系。

**追问**：HMB 掉了怎么办？为什么不能把 journal 唯一副本放 HMB？

#### A21. ZNS、FDP、OCSSD 各自想解决什么问题？

**简答**：三者都把部分 FTL 职责上移主机：ZNS 按 zone 顺序写、设备不做 GC；FDP 让主机
给放置提示；OCSSD 暴露通道/plane 给主机 FTL。

**展开**：
- **ZNS/FDP 是 NVMe 2.x 当前的标准化方向**：ZNS 用 zone/write pointer 顺序写，
  FDP 用 placement ID 给放置提示。
- ZNS：减少 WAF 和设备 GC；FDP：设备按提示分组数据，比 multi-stream 更标准。
- **OCSSD 主要是研究/开放通道形态，产品采用少**，不是当前主流；别把它和 ZNS/FDP
  并列为“主流方案”。
- 代价：主机软件复杂度、生态支持、隔离/QoS。

**追问**：ZNS 为什么能降低 WAF？FDP 和 multi-stream 的区别？

#### A22. SLC cache 是什么？

**简答**：先用 SLC 模式块接收写入，提供高速突发；空闲或缓存满时把数据折叠（fold）到
TLC/QLC，再回收 SLC 块。

**展开**：
- 写命中 SLC cache 快；缓存满后要么直接写 TLC，要么触发 GC，性能下降。
- 掉电一致性：SLC cache 中的数据也要有映射/日志。
- 代价：SLC 块占用容量、增加 WAF/GC、磨损。
- 消费级常用；企业级更看重稳态。

**追问**：SLC cache 越大越好吗？掉电时怎么恢复？

#### A23. 多流（multi-stream）/ 温区（temperature）是什么？

**简答**：主机给数据打 stream/温度标签，设备把同寿命数据放在一起，减少 GC 时冷热混合，
降低 WAF。

**展开**：
- 热数据频繁更新，冷数据长期不变；混放会导致 GC 反复搬冷数据。
- 设备按 stream 分配不同 SB/块组；需要额外映射和空间。
- **multi-stream 在 NVMe 1.3 引入，但生态采用有限**；FDP 是更新、更主流的
  标准化放置提示机制。
- 没有主机提示时，设备可用访问频率推断温度。

**追问**：多流为什么能降 WAF？没有主机支持怎么做？

#### A24. 什么是 PLP？没有电容怎么保证掉电一致性？

**简答**：PLP 用电容/超级电容在掉电后维持主控和 DRAM 一段时间，把在途数据和元数据刷到
NAND；没有电容时只能靠写穿/日志/顺序保证可恢复。

**展开**：
- 企业级 SSD 通常有 PLP；消费级常没有。
- 有 PLP：掉电后 flush DRAM 中的映射/缓存，保证已回执数据落盘。
- 无 PLP：禁用或限制 VWC，metadata 先写 NAND，journal + checkpoint，接受“最后一点数据可能丢”。
- 关键不是“不丢”，而是“可恢复、不损坏、有界”。

**追问**：PLP 电容要撑多久？没有电容怎么向主机承诺？

#### A25. 什么是端到端数据保护（E2E / DIF / PI）？

**简答**：端到端保护在主机和存储设备之间加校验（如 T10 PI 的 CRC + tag），防止数据在
传输/缓存/错位写入时静默损坏；它不替代 NAND ECC。

**展开**：
- PI 通常 8 B：CRC16 + application tag + reference tag。
- 可检测 misdirected write、lost write、torn write。
- 需要 host/HBA/控制器共同支持；格式要与块大小对齐。
- NAND ECC 保护介质，E2E 保护路径。

**追问**：PI 的 reference tag 怎么用？为什么 E2E 不能替代 ECC？

#### A26. RBER 和 UBER 是什么？1e-15 从哪来？

**简答**：RBER 是纠错前的原始位错率，UBER 是纠错后仍不可纠的位错率；目标是按产品等级
和规范定的，不是物理常数。常见口径是消费级约 1e-15、企业级约 1e-16 或更低。

**展开**：
- JEDEC JESD218 一类规范把 client/enterprise 的 UBER 目标分开；具体数值以最新规范
  和产品规格为准。
- **不要把 1e-15 说成“企业级目标”**：企业级通常要求更低；1e-15 更接近消费级/通用口径。
- NAND 随 P/E、retention、read disturb 变差，RBER 上升；ECC 强度要保证全生命周期达标。
- 面试要说“目标值 + 依据”，不要说“NAND 天然 1e-15”。

**追问**：RBER 怎么测？ECC 失败率怎么估？

#### A27. 什么是 read retry？

**简答**：ECC 失败后，主控调整 NAND 读参考电压/重读（read retry），再尝试解码；
仍失败则软判决/RAID/搬移。

**展开**：
- NAND 的阈值电压会漂移；固定读电压可能落在错误位置。
- 厂商提供 read retry 表/寄存器；主控按序尝试。
- LDPC 软判决需要多次读不同电压。
- 记录 ECC 位数/重试次数，供 PFA 和读 scrub。

**追问**：read retry 和 ECC 的关系？什么时候应该标坏/搬移？

#### A28. 坏块怎么管理？

**简答**：出厂坏块在 OOB/spare 标记，运行期坏块由编程/擦除/读失败产生；主控用 BBT 记录、
Spare 块替换、避免回到 Free Pool。

**展开**：
- 出厂扫描：先读后擦，识别厂商坏块标记。
- 运行期：操作失败 + 重试仍失败 → 标坏、隔离、搬移有效数据。
- BBT 要持久化并多副本；掉电不能丢。
- 预留 Spare/OP 保证容量不因坏块无声流失。

**追问**：坏块表怎么保证掉电一致？坏块替换和 OP 的关系？

#### A29. 什么是 interleaving / 多通道并行？

**简答**：多通道、多 CE、多 LUN、多 plane 提供并行；聚合带宽受总线、die busy、
ECC/DMA/CPU、功耗和调度限制。

**展开**：
- channel 级并行需要不同通道；同通道多 CE 共享总线。
- LUN 可独立执行命令；plane 可并行编程/读。
- 调度要避免把请求集中到一个 die。
- 理论带宽 = 并行度 × 页大小 / 操作时间；实际受瓶颈限制。

**追问**：为什么增加通道不一定线性提升？plane 并行的约束是什么？

#### A30. 主控固件的启动流程一般是什么？

**简答**：上电 ROM → bootloader → 固件校验/加载 → 时钟/内存/外设初始化 → NAND 探测/ONFI →
BBT/介质扫描 → checkpoint/journal 恢复 → ready。

**展开**：
- 早期用保守时序，确认器件后再切高速。
- 介质版本不匹配可能格式化；掉电恢复要重放 journal。
- 固件更新要有双镜像/回滚。
- 启动时间也是产品指标。

**追问**：启动过程中掉电怎么办？如何保证固件不被刷坏？

### 卷 B：定量与设计

#### B1. 1 TB、4 KiB IU、4 B/entry 的 L2P 表有多大？放哪？

**简答**：1 TB / 4 KiB = 2^28 条，4 B/条 = 1 GiB。

**推导**：
- 1 TB = 2^40 B；4 KiB = 2^12 B；条数 = 2^28；×4 B = 2^30 B = 1 GiB。
- 若 IU = 512 B，条数 ×8，表变成 8 GiB；所以大容量 DRAM-less 必须用更大 IU 或 cache。
- 实际还要算 OP/元数据；按物理映射空间算会比 1 GiB 更大。

**落点**：有 DRAM 就放 DRAM；DRAM-less 放 NAND 全表 + SRAM region cache，必要时用 HMB。

**追问**：4 KiB IU 对 WAF 有什么影响？为什么不能无限增大 IU？

#### B2. 给定 tR/tPROG 和并行度，怎么估读写带宽？

**简答**：理论上限 ≈ 并行度 × 页大小 / 操作时间；实际取总线、ECC、调度、功耗的最短板。

**推导**：
- 读：`N_ch × N_plane × page / tR`；写：`N_ch × N_plane × page / tPROG`。
- 例：8 通道 × 4 plane × 16 KiB / 50 μs ≈ 10.5 GB/s（读）；写 600 μs ≈ 0.87 GB/s。
- **这是【本仓/旧器件】口径**：单通道 ONFI 400 MT/s × 8 bit ≈ 400 MB/s；8 通道 ≈ 3.2 GB/s。
- 当前主流同步接口（NV-DDR/NV-LPDDR）到 1.2~2.4 GT/s 量级，总线更宽；
  实际仍要减 ECC/CRC/元数据开销，并考虑 die busy、调度空转。

**追问**：为什么随机写比顺序写慢？QD 提高后瓶颈会转移到哪？

#### B3. WAF 怎么定义？GC 如何推高 WAF？

**简答**：WAF = NAND 实际写入 / 主机写入；GC 搬移有效页是主要来源。

**推导**：
- 设 victim 有效页比例 u；回收 1 页空间要搬 `u/(1-u)` 页。
- 稳态 WAF ≈ `1/(1-u)`；u 越高 WAF 越差。
- 均匀随机 + greedy GC 下 `u ≈ 1/(1+OP)`（OP 按相对用户容量计），所以 `WAF ≈ 1 + 1/OP`。
- OP=10% 时理论上限约 11；实际因热冷分离、SLC cache、victim 选择低于上限，不能把 11 当实测值。

**追问**：为什么实际 WAF 常低于公式？你会怎么测 WAF？

#### B4. OP 与稳态 WAF、寿命、性能是什么关系？

**简答**：OP = 物理容量 − 用户容量；OP 越大，GC 越容易找到低有效页 victim，WAF 和尾延迟
越低，但可用容量越小。

**展开**：
- 企业级常用更高 OP 换稳态性能和寿命。
- 消费级用 SLC cache/动态 OP 平衡。
- OP 不是越大越好：成本、容量、GC 触发频率都要算。
- 10% 是本仓选择，不是行业唯一值。

**追问**：动态 OP 怎么实现？OP 和 endurance 的关系怎么估？

#### B5. 用 Little's law 解释 QD、IOPS、延迟。

**简答**：平均在途请求 `L = 吞吐 λ × 平均延迟 W`；即 `QD ≈ IOPS × 延迟`。

**推导**：
- 100k IOPS × 100 μs = 10 个在途请求。
- QD 增加可提高吞吐，但延迟也上升；到瓶颈后吞吐饱和。
- 随机写还要叠加 GC 的额外延迟。

**追问**：为什么 QD 从 1 加到 32，IOPS 不线性？BOT QD=1 意味着什么？

#### B6. L2P cache 命中率和工作集怎么估？

**简答**：命中率取决于访问局部性；SRAM 需求 = cache 行数 × 每行映射数据 + 状态开销。

**推导**：
- 本仓 64 region × 2 KiB = 128 KiB，覆盖 64 × 512 LBA = 16 MiB 逻辑空间。
- 命中率高则 miss 少；miss 要读 NAND，增加延迟和元数据流量。
- 提高命中：更大 cache、预取、热冷分离、顺序检测。
- 代价：SRAM 占用、查找延迟、回写复杂度。

**追问**：CLOCK 为什么比 LRU 适合？脏行什么时候回写？

#### B7. GC 成本怎么算？

**简答**：GC 成本 = 搬移有效页的读 + 写 + 擦除；有效比例 u 越高，回收越贵。

**推导**：
- 回收 1 页空间搬 `u/(1-u)` 页；再加擦除和映射更新。
- 选择 victim 要看收益/成本，不只看有效页数。
- GC 还占用通道/ECC/CPU，和前台竞争。

**追问**：greedy 和 cost-benefit 的区别？什么时候触发 GC？

#### B8. 掉电恢复时间怎么估？Journal 大小怎么定？

**简答**：恢复时间 ≈ checkpoint 加载 + journal 回放 + 可能的扫描；journal 大小由
checkpoint 间隔内的元数据写入量决定。

**推导**：
- journal 条目速率 ≈ 主机写速率 × 每写元数据条目数。
- journal 容量 = 速率 × 最长 checkpoint 间隔 × 安全系数。
- 太大恢复慢，太小频繁 checkpoint；要折中。
- 恢复过程再掉电要幂等。

**追问**：checkpoint 期间掉电怎么办？journal 满了怎么办？

#### B9. ECC 开销怎么算？

**简答**：BCH(m=13,t=4) 的 parity = m × t = 52 bit ≈ 6.5 B，本仓存 8 B；相对 520 B 数据
开销约 1.5%。

**推导**：
- 母码码长 n = 2^m − 1 = 8191 bit；t=4 → 52 parity bit；实际是缩短码。
- 8 B parity / 528 B CW ≈ 1.5% 空间开销。
- **这是【本仓/旧平台】的 BCH 口径**；主流 TLC/QLC 用 LDPC，parity/码率不能直接套。
- 纠错能力只有 4 bit/520 B；TLC/QLC 需要更强 LDPC。
- ECC 延迟与 t、码长、解码算法相关。

**追问**：为什么 BCH 的 t 不能随便加大？LDPC 的码率怎么选？

#### B10. 设计题：1 TB TLC + 1 GB DRAM 的 FTL，你怎么选？

**简答**：4 KiB IU 对应 1 GiB L2P 表。按商品口径 1 GB = 1 GiB 时，表**刚好占满** DRAM，
没有空间给 cache/缓冲/元数据；按十进制 GB 则更不够。所以实际要更大 DRAM，或增大 IU/
压缩/分层。

**要点**：
- 映射：4 KiB IU 平衡表大小与 WAF；若 DRAM 只有 1 GB，可改用 8 KiB IU（表减半）
  或 hybrid/部分 cache，代价是 WAF 或 miss。
- L2P：DRAM 全表 + 小 cache；掉电靠 PLP 或 journal + checkpoint。
- GC/WL：多流/温度、OP、victim 选择、后台配额。
- 可靠性：LDPC、read retry、PFA、RAID/副本。
- 接口：NVMe 多队列、PRP/SGL、中断/轮询。

**追问**：如果 DRAM 只有 256 MiB 怎么办？PLP 电容怎么选？

#### B11. 设计题：DRAM-less 256 GB eMMC，怎么隐藏 L2P miss 延迟？

**简答**：4 KiB IU 表 256 MiB，SRAM 放不下；用 NAND 全表 + SRAM region cache，
靠预取/写缓冲/顺序检测隐藏 miss。

**要点**：
- 增大 IU 可缩小表，但 WAF 上升；要算总成本。
- HMB 可借主机 DRAM 放 cache。
- 写路径尽量顺序、批量，减少随机 miss。
- 元数据日志/检查点保证掉电恢复。

**追问**：miss 延迟怎么估？什么时候该用 HMB？

#### B12. 设计题：没有掉电电容，怎么保证一致性？

**简答**：企业级用 PLP；没有电容时靠写穿/日志/顺序和 checkpoint 保证可恢复。
消费级主流往往**保留 VWC 换性能**，靠主机 FLUSH/fsync 收口，接受掉电丢最后一点数据；
不是所有场景都禁用 VWC。

**要点**：
- 企业级：PLP 电容撑到把 DRAM/缓存刷完；没有 PLP 就不承诺已回执数据全持久。
- 消费级无 PLP：常保留 VWC，主机用 FLUSH/fsync 建立持久性屏障；文件系统日志兜底。
- 元数据先写 NAND，再改内存映射；program-before-map。
- journal + checkpoint，恢复时重放/截断；FUA/FLUSH 语义要明确。
- 掉电检测后尽早停止接收新写，flush 关键元数据。

**追问**：怎么证明“不丢已回执数据”？掉电测试怎么做？

#### B13. 设计题：加 SLC cache，写路径/迁移/一致性怎么设计？

**简答**：SLC 块做写缓存，快写；后台折叠到 TLC，回收 SLC 块；要保证映射和掉电一致性。

**要点**：
- 写路径：host → SLC block → 映射；fold → TLC → 更新映射 → 回收 SLC。
- 缓存满/空闲/温度触发 fold；fold 与前台竞争。
- 掉电：SLC 中数据也要 journal/映射；恢复后继续 fold 或丢弃未确认数据。
- 代价：容量、WAF、磨损；企业级可能不用。

**追问**：SLC cache 写满后性能为什么断崖？怎么避免？

#### B14. 设计题：支持 ZNS，FTL 哪些模块要改？

**简答**：ZNS 把 LBA 空间分成 zone，主机顺序写，设备按 write pointer 追加；设备不做 GC，
WAF 接近 1。

**要点**：
- FTL 只需 zone → PBA 顺序映射；无需复杂 L2P cache/GC。
- 需要 zone 管理命令：open/close/finish/reset、zone report。
- 主机负责数据放置和回收；设备保证顺序/隔离。
- 代价：主机软件改造成本，随机写不适用。

**追问**：ZNS 怎么处理 zone 容量小于 zone 大小？掉电后 write pointer 怎么恢复？

#### B15. 性能题：随机写 IOPS 要翻倍，先看哪五个地方？

**简答**：先分清瓶颈：host 接口/QD、写缓存、GC、映射 cache、NAND 时序/ECC、CPU。
按 profile 定位，不要盲调。

**要点**：
- BOT QD=1 时先换 UAS/NVMe 或增加内部并行。
- 检查 GC 是否在前台、WAF、OP。
- L2P cache 命中率、miss 延迟。
- SLC cache/写缓冲、批量合并。
- ECC/CRC CPU 占用、DMA、调度。

**追问**：怎么证明瓶颈在 GC 而不是 NAND？需要哪些计数器？

#### B16. 性能题：读延迟 P99 过高，怎么定位？

**简答**：P99 高通常来自排队、GC/后台干扰、L2P miss、NAND 重读/ECC、DMA/中断；
要分段打点定位。

**要点**：
- 记录每段耗时：提交 → 调度 → NAND → ECC → 完成 → 主机。
- 检查 GC/WL 是否抢占；配额/must-run。
- L2P cache miss 和元数据读。
- read retry/ECC 位数、坏块。
- 队列深度和 HOL blocking。

**追问**：平均值正常但 P99 高说明什么？怎么压低尾延迟？

#### B17. 设计题：多通道调度器怎么保证公平与读优先？

**简答**：每通道/每 die 独立队列 + 读优先 + 老化/配额 + 背压；目标是避免 HOL blocking
和把读饿死。

**要点**：
- 读优先、写批量、后台配额；must-run 只放防死锁动作。
- 按 die 并行，不把请求集中到一个通道。
- 用 credit/token 限速，避免后台把前台拖垮。
- 监控通道利用率、队列深度、尾延迟。

**追问**：公平和 QoS 冲突时怎么取舍？怎么证明读没有被饿死？

#### B18. 设计题：坏块管理如何避免容量无声流失？

**简答**：唯一账本 + 唯一闸门：坏块不得留在 Free Pool；Spare 按 plane 补充；
BBT 持久化且掉电一致。

**要点**：
- 出厂扫描、运行期隔离、Block Sparing。
- 池计数用访问器，不手工维护多份。
- 坏块/退役块有明确状态迁移。
- 定期校验账本；容量损失要可解释。

**追问**：坏块表和 OP/Spare 的关系？怎么构造“漏账”负例？

#### B19. 设计题：FTL 元数据掉电一致性怎么配 journal + checkpoint？

**简答**：journal 记录增量、checkpoint 做全量快照；先写日志再改内存，checkpoint 截断
前日志不能擦。

**要点**：
- WAL 顺序：program-before-map；写成功后再入账。
- checkpoint epoch/版本防止旧日志覆盖新状态。
- 双副本/镜像；恢复时先定位最新 checkpoint，再回放。
- 任何阶段掉电都要幂等，恢复可重入。

**追问**：checkpoint 写一半掉电怎么办？journal 和 L2P 回写谁先？

#### B20. 设计题：NAND 换成 TLC，读恢复/PFA 要怎么改？

**简答**：更强 ECC（LDPC/软判决）、更多 read retry 档位、更积极的 read scrub/PFA，
并把温度/retention 纳入阈值。

**要点**：
- TLC RBER 更高，BCH t=4 不够。
- read retry 表更复杂，可能需要软读多次。
- PFA 看 ECC 位数趋势、重试次数、读次数。
- GC/WL 要避免把冷数据反复搬移；SLC cache 可能必要。

**追问**：PFA 阈值怎么定？怎么证明读恢复真的生效？

### 卷 C：项目与调试

> 本卷答案按“面试可讲”的口径写；涉及实测数字的地方标了「按最新实测更新」。
> 你的项目状态以 `docs/design/known_open_items.md` 和最近一次上板记录为准，未上板就说未上板。
> **本卷是项目证据，不是行业标准**：回答时必须区分“本仓选择”与“主流做法”，并说明差异和代价。

#### C1. 用 2 分钟介绍你的项目。

**简答**：一句话：在 STM32H743 + MT29F4G08 上做一个分层软件 SSD，重点是把 HIL / FTL / FC
的边界、队列与完成、掉电恢复讲清楚。

**STAR 模板**：
- **S（背景）**：平台无外置 DRAM、无硬件 ECC/FC；目标不是做产品，而是学习主控设计。
- **T（任务）**：把裸 NAND 变成可被 USB MSC 访问的块设备，并验证功能、掉电与性能。
- **A（行动）**：
  - HIL：USB MSC BOT/SCSI 映射、请求拆分、组完成、VWC/deferred error、超时与会话代次。
  - FTL：DRAM-less，L2P 全表 4 MiB 在 NAND，SRAM 只放 64 region × 2 KiB cache；
    wbuf、program-before-map、journal + checkpoint、GC/WL/BBT、读恢复。
  - FC：软件 FC，命令/描述符链/队列、软件 BCH t=4、CRC-32、加扰、MDMA/PIO。
- **R（结果）**：UT 318/318、H2testw、CDM、掉电循环；具体数字按最新实测填
  （例如 H2testw 约 900~1000 MB/s、CDM Q1T1 约 1.0 GB/s、RND4K 约 0.8 GB/s，
  以最近一次记录为准）。
- **L（局限）**：RAID 未实现、BOT QD=1、软件 ECC 受 CPU 限制、无 DRAM、多 LUN 未充分验证。

**追问**：这个项目最像真实主控的地方是什么？最不像的地方是什么？

#### C2. 为什么选软件 FC + 单 FTL + DRAM-less？

**简答**：目标是学主控，不是做产品；硬件没有专用 FC/ECC/DMA，所以用软件 FC 复现分层；
单 FTL 简化全局地址；DRAM-less 是 SRAM 容量约束。

**展开**：
- 主流：硬件 FC + 多核/多实例 FTL + DRAM/HMB；**是否拆多实例因厂商而异**，
  不是唯一形态。
- 本仓是学习型裁剪：单 FTL、软件 FC、无 DRAM。
- 代价：CPU 做 ECC/CRC、吞吐低、单线程、BOT。
- 收益：能把 HIL/FTL/FC 边界、队列/完成、掉电恢复讲透。
- 单 FTL 的取舍：全局 LBA 简单，但少了多实例并行/隔离的练习。

**追问**：如果给你真实主控平台，你先换哪一层？

#### C3. 一条写请求从 SCSI 到 NAND 再回来，经过哪些层？

**简答**：SCSI WRITE(10) → HIL 解析/组提交 → FTL wbuf 攒页/分配 → FC 描述符链 →
NAND 编程 → 完成回调 → L2P/Journal/BST → HIL 完成/CSW。

**展开**：
- HIL：请求对象、槽、组、完成标志；非 FUA 可早回执。
- FTL：wbuf、allocator、program-before-map、L2P dirty、journal。
- FC：命令/描述符/队列、ECC/CRC/加扰、UOP/FMC、状态/ECC 回写。
- 完成：FTL 结算，HIL 发 CSW；错误走 deferred error/sense。

**追问**：哪个阶段掉电会丢数据？哪个阶段可以早回执？

#### C4. 掉电恢复怎么设计？哪个时刻掉电会丢数据？

**简答**：核心是“先编程后映射 + journal + checkpoint + 顺序屏障”；掉电后重放 journal、
加载 checkpoint、必要时扫描。

**展开**：
- 已回执但未落盘的写：VWC 下可能丢，靠 FLUSH/FUA 收口。
- 编程成功但映射未入账：journal 保证恢复。
- checkpoint 截断 journal 要有顺序；恢复要幂等。
- 证明：随机掉电循环 + 数据校验 + 恢复日志。

**追问**：哪个时刻最危险？怎么证明“不丢已回执数据”？

#### C5. 你项目里最难的 bug 是什么？

**简答**：示例：FTL speed 测试中 ring 满 + drain stall 误判导致吞吐崩塌/卡住；
根因是把“暂时满”当成“永久 stall”。

**STAR 示例**：
- **S**：长时间随机写后吞吐骤降或卡住。
- **T**：定位是 NAND、FC 还是 FTL 调度。
- **A**：加 ring 占用/drain 状态计数器，复现；检查 credit/唤醒路径；修正判据。
- **R**：UT + 板端 speed 复跑恢复；补负例防回归。
- **L**：教训是“状态判据要有区分力”，不能只看一个布尔量。

**提醒**：换成你自己的 bug；必须能说清现象、根因、证据、修复、回归。

**追问**：怎么证明修好了？怎么防止回归？

#### C6. HardFault 怎么定位？

**简答**：先保现场：栈帧、EXC_RETURN、CFSR/HFSR/MMFAR/BFAR、PC/LR；再判断是总线/
内存/用法/硬件异常。

**展开**：
- Cortex-M7 异常帧；`fault_port.c` 保存现场。
- 常见：空指针、越界、栈溢出、未对齐、DMA 踩内存、cache 不一致。
- 用 map/反汇编定位 PC；检查调用栈和变量。
- 复现负例 + 断言/守卫；release 也要有运行期拒绝。

**追问**：HardFault 和 MemManage/BusFault 怎么区分？怎么抓调用栈？

#### C7. 断言失败/静默失效怎么排查？

**简答**：静默失效是“跑通但功能没生效”；要靠负例、计数器、注入和“功能确实改变输出”的
证据，不能靠零告警。

**展开**：
- 例：CRC 恒通过、状态字节丢弃、`plane_paa[]` 未填、断言恒真。
- 方法：构造必然失败的负例；检查中间状态；对比开关前后输出。
- 断言只在 debug；release 要有运行期拒绝。
- 记录证据：日志、计数器、板端结果。

**追问**：举一个你项目里的静默失效风险？怎么构造负例？

#### C8. D-Cache 与 DMA 一致性怎么处理？

**简答**：CPU 写内存后启动 DMA 要 clean；DMA 写内存后 CPU 读要 invalidate；
缓冲区按 cache line 对齐，或用 non-cacheable 内存。

**展开**：
- 本仓 FC 页缓冲在 `AXI_NOCACHE`；2D 拷贝源若可缓存，按 32 B 边界 clean。
- 否则 CPU 看到旧数据/DMA 读到旧数据。
- 还要内存屏障保证顺序。
- 调试时 SWD 读可缓存内存也可能看到旧值。

**追问**：clean 和 invalidate 的区别？为什么按 cache line 对齐？

#### C9. 怎么测性能？H2testw、CDM、UT 分别证明什么？

**简答**：UT 证功能/回归；H2testw 证顺序吞吐 + 数据完整性；CDM 证随机/顺序/QD 性能；
掉电/压力证可靠性。

**展开**：
- H2testw：写满 + 读回校验，适合 U 盘。
- CDM：QD1/QD32、顺序/随机；BOT 下 QD>1 无意义。
- UT：分层功能，不证性能。
- 每项给口径和版本，避免“跑分即结论”。

**追问**：为什么 BOT 下 Q32T1 是 0？怎么测真实随机 IOPS？

#### C10. 怎么测掉电？

**简答**：在写/GC/CP 的随机时刻断电，重启后校验数据、恢复时间、日志和映射一致性；
重复多轮。

**展开**：
- 受控继电器/电源开关；记录断电时刻。
- 校验已回执数据（按 VWC 语义）和文件系统一致性。
- 检查 journal/CP 恢复路径、坏块、重复上电。
- 失败要能复现并定位到阶段。

**追问**：怎么区分“允许丢的最后数据”和“不该丢的数据”？

#### C11. 怎么测读干扰、保持性、坏块？

**简答**：读循环测读干扰，高温/长时间测保持性，P/E 循环测磨损，注入/实际坏块测 BBT
和读恢复。

**展开**：
- 读干扰：对同一块反复读，观察 ECC 位数/失败。
- retention：写后高温烘烤再读。
- 坏块：标记/替换/搬移/容量账本。
- 需要判据和阈值，不只看“能读”。

**追问**：ECC 位数上升多少该搬移？PFA 阈值怎么定？

#### C12. UT 怎么设计负例？怎么避免“判据没有区分力”？

**简答**：负例要能让错误路径真的执行，并验证“该失败时失败、不静默成功”；
用注入/桩/边界值。

**展开**：
- 注入 NAND 错误、超时、掉电、池满、非法参数。
- 检查返回码、状态、资源回收、无双重完成。
- 覆盖 M/N/K：红过/缝已确认/不可构造。
- 每个断言要有负例（C7）。

**追问**：怎么证明负例不是恒真？怎么测 release 路径？

#### C13. 提交/完成怎么配对？超时、拔出、复位怎么回收？

**简答**：用请求 id/tag 和组完成表配对；超时/拔出/复位按会话代次回收，避免重复完成
或资源泄漏。

**展开**：
- 提交与完成解耦；完成只认 tag。
- 超时要尽力中止，不能假设 NAND 立即停。
- 会话代次区分新旧主机会话。
- 资源归属：槽、buffer、FC 命令。

**追问**：超时后 NAND 还在跑怎么办？怎么防 double completion？

#### C14. 多通道/多 LUN 调度怎么工作？瓶颈在哪？

**简答**：每 die 后端服务 + 全局派发；读优先、后台配额、must-run；瓶颈常是单线程
CPU/ECC 或 BOT。

**展开**：
- 每轮 `fc_service` 有上限；先 READ 后 WRITE 后后台。
- die 级 L2P cache/队列，避免跨 die 争用。
- 多 LUN 共享全局 LBA，data die 由 PBA 决定。
- 用计数器看通道利用率/队列深度。

**提醒**：本仓硬件是 1 channel × 1 CE × 1 LUN；多 LUN 是设计/代码路径，
验证状态以台账为准。

**追问**：为什么不是所有 die 都满速？怎么发现 HOL blocking？

#### C15. 你的项目有哪些未验证/已知限制？怎么诚实表达？

**简答**：诚实分层：已设计、已构建、已上板验证；RAID 未实现、BOT 单命令、
软件 ECC 慢、无 DRAM、多 LUN 范围有限。

**展开**：
- 用台账 `docs/design/known_open_items.md` 说明风险和缺口。
- 面试官更看重你知道边界和验证方法。
- 不要把“UT 通过”说成“产品验证”。

**追问**：哪个限制最影响性能？你下一步怎么解？

#### C16. 如果给你更多时间，你先做什么？

**简答**：先收口已知风险/未验证项，再做性能（ECC/调度）和接口（NVMe/UAS），
最后扩展容量/TLC/多 LUN。

**展开**：
- 按影响 × 风险排序。
- 每项给验证判据。
- 不堆功能，先保证正确性和可观测性。

**追问**：为什么先做可观测性？

#### C17. 为什么做存储主控？你的学习方法是什么？

**简答**：存储主控是硬件/固件/协议/可靠性的交叉点；本项目让我从 NAND 物理一路做到
主机接口，能讲清每层取舍。

**展开**：
- 学习路径：文档 → 主流对照 → 实现 → 上板 → 负例。
- 兴趣点：掉电恢复、GC/WAF、队列/调度。
- 与岗位匹配：固件、底层、性能、可靠性。

**追问**：你最近学的一个 storage 概念是什么？

#### C18. 你和团队/导师有分歧时怎么处理？

**简答**：先对齐目标和判据，用数据/原型而不是职位压人；记录决策和重估条件。

**展开**：
- 例：某设计选择分歧，先做小实验/查主流出处，再决定。
- 保留不同意见和触发条件。
- 事后复盘。

**追问**：如果对方是资深工程师且坚持？

#### C19. 你最大的失败是什么？学到了什么？

**简答**：讲一个真实失败：误把“跑通/零告警”当验证，后来发现功能没生效；
从此用负例和证据。

**展开**：
- 现象、根因、修复、回归。
- 学到：判据要有区分力；验证状态如实标注。
- 现在怎么做：负例、计数器、板端证据。

**追问**：这个教训怎么改变了你的工作方式？

#### C20. 你有什么问题问我们？

**简答**：问团队的主控架构、验证流程、性能目标、代码评审、故障文化、成长路径。

**展开**：
- 例：FTL 是 DRAM 型还是 DRAM-less？ECC 硬件还是软件？NVMe 队列深度？
- 验证：掉电/读干扰/性能怎么测？
- 团队：新人怎么上手？代码评审怎么做？

**追问**：这些问题反映你在意什么？
