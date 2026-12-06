# 存储主控设计问答（基础问答 + 要点速查 + 追问链）

> **用途**：第一部分按 9 轮铺广度，每题有「读 / 简答 / 展开 / 追问 / 追问要点」；
> 第二部分是 70 道核心要点速查；第三部分是 12 条追问链，练连续推导。
> 先自己答，再看第一部分的展开；复习时用第二部分的简答和第三部分的追问链串联。
>
> **性质**：这是学习材料，不是设计文档。第一部分用于理解机制；第二部分是要点口径；
> 第三部分是追问路径。项目相关结论必须回到本仓文档、代码与实测证据核对。
>
> **配套阅读**：
> - `docs/design/storage_controller_design.md`：主控设计要点手册（知识参照，不是本仓契约）
> - `docs/design/controller_target_features.md`：主控 SoC 功能块、FTL 功能块、ADR 与主流对照
> - `docs/design/ftl_design.md`、`docs/design/fc_nand_design.md`、`docs/design/hil_design.md`：本仓三层设计
> - `docs/architecture.md`、`docs/hardware_contract.md`：软件分层与当前平台
> - `docs/glossary.md`：术语与中英对照

## 怎么用

1. **先答后读**：看到题先合上文档，用 3~5 句话写出你的预测；答不出再读。
2. **对照第一部分的展开**：每题都有简答/展开；先自答，再逐条对照，标出差距。
3. **每题给定位**：答案必须能落到 `docs/...` 的章节；只说结论、不给依据，按未答处理。
4. **取舍题四问**：主流怎么做 + 出处、本仓怎么做、代价是什么、什么条件下会重估。
5. **反例题给负例**：能构造一个必然让断言 / 判据失败的场景，才算真懂。
6. **串联理解**：用第二部分的「简答 + 追问要点」复习单题；用第三部分的追问链练连续推导。
7. **卡住就标记**：题号旁写 `?`，汇总后统一讨论；不要用「大概」「应该是」糊过去。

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

每轮学完后，用第三部分的对应链串一遍：链 1/3/7 对应可靠性与写路径，链 4 对应读恢复，
链 5/9 对应 GC/坏块，链 6 对应 FC 数据路径，链 10 对应 NVMe，链 12 对应项目复盘。

## 第一部分：基础问答

> 每轮先给问题，再给「读 / 简答 / 展开 / 追问 / 追问要点」；★ 核心必答，☆ 进阶 / 选答。

### 第 0 轮：全景与定位

#### 0.1 主控对主机隐藏了哪三件事？如果分别缺失，主机侧会看到什么现象？

**读**：`docs/design/storage_controller_design.md` §1.1

**简答**：主控隐藏地址翻译、可靠性、并行与调度三件事；缺失时主机会直接看到 NAND 的擦除/坏块限制、数据错误和性能崩塌。

**展开**：
- 地址翻译：主机只给 LBA，主控负责 LBA→PBA/PAA、擦除/坏块/GC；缺失时主机要自己处理“写前擦除”，表现为写失败或性能骤降。
- 可靠性：ECC/CRC/retry/RAID 把 RBER 压到 UBER 目标；缺失时读失败或静默损坏直接暴露。
- 并行与调度：多通道/多 plane/队列把带宽和延迟做到可接受；缺失时单 die 串行，吞吐低、尾延迟高。

**追问**：如果只缺可靠性、不缺地址翻译，主机看到的是“读失败”还是“读错数据”？

**追问要点**：两种都可能。ECC 不可纠 → 读失败；ECC 误纠且没有 CRC/PI 兜底 → 静默读错。关键不是“有没有 ECC”，而是“有没有检测层 + 端到端校验”。

---

#### 0.2 「翻译机 + 调度器 + 可靠性引擎 + 映射管理器」分别主要由哪层承担？边界画在哪？

**读**：`docs/design/storage_controller_design.md` §〇；`docs/architecture.md`

**简答**：翻译机 = HIL + FTL，调度器 = HIL/FTL/FC 的队列与仲裁，可靠性引擎 = FC 的 ECC/CRC + FTL 的 journal/checkpoint，映射管理器 = FTL。

**展开**：
- HIL：把主机协议翻译成内部请求，管队列、门铃、完成。
- FTL：LBA→PBA、GC/WL/BBT、journal/checkpoint。
- FC：把命令/描述符变成 NAND 时序，做 ECC/CRC/加扰/DMA。
- 边界：HIL 不碰 NAND 时序，FTL 不碰寄存器，FC 不做 L2P/GC。

**追问**：如果让 FC 直接做 L2P，会带来什么后果？

**追问要点**：硬件要维护映射表/GC 策略，复杂度和灵活性都变差；主流是把映射留在 FTL/固件，FC 只做执行。

---

#### 0.3 数据面、控制面、可靠性面三条主线分别贯穿哪些模块？各举一条本仓的完整路径。

**读**：`docs/design/storage_controller_design.md` §1.3；`docs/design/ftl_design.md` §1.4/§1.5

**简答**：数据面走 host→HIL→FTL→FC→NAND；控制面管队列/门铃/完成/调度；可靠性面管 ECC/CRC、journal/checkpoint、GC/WL/BBT、read recovery。

**展开**：
- 数据面：WRITE(10) → HIL 组提交 → FTL wbuf/allocator → FC chain → NAND program。
- 控制面：SQ/CQ、doorbell、完成状态、超时、调度/配额。
- 可靠性面：ECC/CRC/加扰、journal/checkpoint、GC/WL/BBT、read recovery/PFA。
- 完成路径：NAND 完成 → FTL 结算 → L2P/journal → HIL CSW。

**追问**：掉电时哪条线最关键？

**追问要点**：可靠性面最关键，尤其是写路径的 program-before-map、journal/checkpoint 和完成语义；控制面要保证超时/会话代次不误配。

---

#### 0.4 主控固件与应用 / OS 编程最大的思维差异是什么？为什么「阻塞等待」在这里不可接受？

**读**：`docs/design/storage_controller_design.md` §1.4

**简答**：应用/OS 可以阻塞等 I/O；主控固件通常是单线程/事件驱动，阻塞会让所有通道、主机请求和后台任务一起停摆。

**展开**：
- 主控把等待拆成状态机步骤 + 完成回调 + 超时。
- 每轮只推进一小步，下轮再检查；长延迟操作不能占住 CPU。
- 单线程 superloop 下，阻塞会饿死其他 die、host 请求和 GC。

**追问**：为什么不能用 RTOS 任务阻塞等 NAND？

**追问要点**：本仓是单线程 superloop，没有抢占；阻塞会让 FC/FTL/后台全部停摆。即使有 RTOS，也要避免长时间占用共享通道。

---

#### 0.5 NVMe、SATA AHCI、eMMC CMDQ、UFS 的提交—完成骨架有哪些共性？差异在哪一层？

**读**：`docs/design/storage_controller_design.md` §1.2/§6.2；`docs/design/controller_target_features.md` §2/§3.3

**简答**：共性都是“提交 → 触发 → 执行 → 完成 → 主机收尾”；差异在传输层、队列深度和完成机制。

**展开**：
- NVMe：SQ/CQ + doorbell + phase tag，多队列、PCIe。
- SATA AHCI：命令列表/命令表 + PxCI，单队列、NCQ 32 tag。
- eMMC CMDQ：Task Descriptor List + CMD44/45，最多 32 任务。
- UFS：UPIU + MCQ，多队列，移动主流。

**追问**：BOT 和 NVMe 在队列上的本质差别？

**追问要点**：BOT 是 CBW→data→CSW，同一接口一次一条命令，QD=1；NVMe 多队列/多 tag，能真正并发。

---

#### 0.6 消费级、企业级、移动、嵌入式的需求差异如何映射到架构选择？本仓属于哪一类？

**读**：`docs/design/storage_controller_design.md` §九；`docs/design/controller_target_features.md` §5/§6.1

**简答**：消费级重成本/突发性能，企业级重 endurance/QoS/PLP，移动重功耗/小尺寸，嵌入式重成本/稳定；本仓是学习型嵌入式平台。

**展开**：
- 消费级：SLC cache、TLC/QLC、常无 PLP，追求跑分和成本。
- 企业级：更高 OP、PLP、LDPC、双端口/多路径、稳态 QoS。
- 移动：UFS、低功耗、小封装；嵌入式：eMMC、宽温、稳定。
- 本仓：单通道、SLC、USB BOT、无 DRAM，不能按企业级标准要求。

**追问**：企业级为什么要更高 OP 和 PLP？

**追问要点**：更高 OP 降低稳态 WAF/尾延迟、提升 endurance；PLP 保证掉电后已回执数据不丢。消费级通常用成本换这些。

---

#### 0.7 本仓选择 DRAM-less 是平台限制还是主动取舍？它分别给 FTL、HIL、FC 带来什么约束？

**读**：`docs/design/controller_target_features.md` §6.2/§6.3；`docs/design/ftl_design.md` §1.2/§1.6

**简答**：两者都有：平台没有 DRAM、SRAM 装不下 4 MiB 表，所以必须 DRAM-less；但“NAND 全表 + SRAM region cache + journal/checkpoint”是主动设计。

**展开**：
- FTL：L2P 表在 NAND，SRAM 只缓存 64 region × 2 KiB；miss、脏行回写、掉电一致性都要设计。
- HIL：延迟更长且波动，VWC、超时、完成语义要匹配。
- FC：要高效支持元数据页读写；本仓用描述符链和 CW 级访问。

**追问**：如果给你外置 DRAM，你会先改哪一层？

**追问要点**：先改 FTL。L2P 全表进 DRAM，region cache 的 miss/回写路径首先简化；HIL/FC 接口基本不变。

### 第 1 轮：NAND 器件与协议

#### 1.1 从 channel → CE → LUN → plane → block → page → CW，哪些层级可独立并行？哪些操作必须串行？

**读**：`docs/design/storage_controller_design.md` §2.2；`docs/design/fc_nand_design.md` §2.1

**简答**：不同 channel、LUN/die、同 die 不同 plane 可并行；同一总线/CE 的命令、同一 plane 的 program/read 必须串行。

**展开**：
- 可并行：不同 channel、不同 LUN/die、同 die 不同 plane（受命令约束）。
- 同 channel 的不同 CE 共享数据总线，不能真正并行传输。
- 必须串行：同一总线/CE 的命令、同一 plane 的 program/read、块内未擦先写。
- cache read/program 可让数据传输与内部操作重叠。

**追问**：为什么同一 channel 的多 CE 不能真正并行？

**追问要点**：它们共享数据总线和片选时序；可以交错发命令，但数据传输出串行，不能把总线带宽翻倍。

---

#### 1.2 读、编程、擦除的物理机制与不对称性，如何决定 FTL 的写路径与垃圾回收（GC）设计？

**读**：`docs/design/storage_controller_design.md` §2.3

**简答**：读单位页、编程单位页、擦除单位块；编程只能 1→0、擦除恢复 1；tPROG/tBERS 远大于 tR，所以 FTL 必须异地更新。

**展开**：
- 写新页到新 PBA，再改 L2P；旧页变无效，等待 GC。
- wbuf 攒整页再写；GC 搬有效页；WL/OP 处理磨损和空间。
- 擦除粒度大于写粒度，是 FTL 存在的根本原因。
- 时间不对称影响吞吐：写受 tPROG 限制，读受 tR 限制。

**追问**：如果 tPROG 远大于 tR，对调度有什么影响？

**追问要点**：写吞吐上限受 tPROG 约束；要靠多 die/plane 并行、写缓冲和读写优先级来隐藏，不能只靠提高 QD。

---

#### 1.3 一次页读在总线上经过哪些阶段？tR 期间 FC / FTL 可以做什么？

**读**：`docs/design/storage_controller_design.md` §3.3；`docs/design/fc_nand_design.md` §3.8/§4.2

**简答**：命令/地址 → tR 等待 → 数据输出；tR 期间同一 die 不能读，但 FC/FTL 可以推进其他 die/channel/plane 和准备下一条链。

**展开**：
- FC 可给其他 die/plane 发命令，处理完成，搬运数据。
- FTL 可算映射、准备下一条 chain、处理写确认/后台任务。
- cache read 可在数据输出时启动下一页读。
- 同一 die 的下一读必须等 ready。

**追问**：cache read 能隐藏 tR 吗？

**追问要点**：能重叠“当前页数据传输”和“下一页内部读”，但不能把单页 tR 变短；没有后续读时收益有限。

---

#### 1.4 ECC 与器件的契约是什么？为什么原始误码率要压到 1e-15 级别？ECC 失败后还有哪些层？

**读**：`docs/design/storage_controller_design.md` §3.6/§八

**简答**：器件保证在寿命/温度/时序范围内 RBER 不超过 ECC 可纠范围；主控把 UBER 压到目标（消费约 1e-15，企业约 1e-16 或更低）。

**展开**：
- ECC 纠随机位错；CRC 抓数据通路/误纠；RAID/副本兜底整片失效。
- ECC 失败后：read retry、软判决、RAID、重读搬移、标坏。
- FC 报 per-CW 状态/ECC 位数，FTL 决策。
- 目标值按产品等级和规范定，不是物理常数。

**追问**：ECC 失败后为什么先 read retry，而不是直接标坏？

**追问要点**：多数失败是阈值漂移/读干扰，可通过调整读电压恢复；标坏代价高，会消耗 Spare 和容量。

---

#### 1.5 ONFI 与 Toggle 的区别是什么？命令集与时序中哪些必须查原文，不能只看二传手？

**读**：`docs/design/storage_controller_design.md` §3.1/§3.2；规则 R12

**简答**：ONFI 是开放标准，Toggle 是另一套接口方向；命令码、地址周期、状态位、时序、read retry、multi-plane 序列都必须查原文。

**展开**：
- 两者在电气/时序/命令细节上不同，不能混用参数。
- 必须查：命令码、地址周期数、状态位、timing mode、cache/multi-plane 序列。
- 本仓 `onfi_1_0.h` 是本地映射，事实仍以 datasheet/ONFI 原文为准。
- 二手博客容易漏版本/器件差异。

**追问**：为什么“能跑通”不能证明时序参数对？

**追问要点**：跑通只说明当前温度/电压/样本下没暴露问题；时序余量不足可能表现为偶发地址/擦除失败，必须按 datasheet 和压力测试验证。

---

#### 1.6 multi-plane 为什么能提升带宽？地址、命令、状态各有哪些额外约束？

**读**：`docs/design/fc_nand_design.md` §3.12；`docs/design/storage_controller_design.md` §3.4

**简答**：multi-plane 让一条命令同时操作多个 plane，页大小/并行度翻倍；约束在地址位、命令序列、每 plane 状态和时序/功耗。

**展开**：
- 地址：plane 位；命令：切换 plane、program/read 确认序列。
- 状态：每 plane 状态、cache program 的 FAILC。
- 时序/功耗/ECC：并行操作可能受总线、功耗和纠错吞吐限制。
- 地址和状态要按 plane 聚合，不能只看一个状态字节。

**追问**：multi-plane 是否总能线性提升带宽？

**追问要点**：不能。受 die/plane 数、总线、ECC/CPU、功耗和调度限制；plane 数增加也可能被单通道瓶颈吃掉。

---

#### 1.7 cache read / cache program 解决什么问题？本仓为什么「受限」使用？

**读**：`docs/design/ftl_design.md` §3.16；`docs/design/controller_target_features.md` ADR-15

**简答**：cache read/program 让数据传输与内部读/编程重叠，提升吞吐；本仓受限使用是因为器件/时序约束、单通道、复杂度和一致性。

**展开**：
- cache read：当前页输出时启动下一页读。
- cache program：当前页编程时接收下一页数据；要看 ARDY/FAILC。
- 一致性/掉电复杂度上升，状态位更多。
- ADR-15 只做受限流水线，不追求满血 cache 模式。

**追问**：受限使用牺牲了什么？

**追问要点**：牺牲峰值吞吐，换实现复杂度、状态正确性和掉电一致性；在单通道学习平台上收益有限。

---

#### 1.8 读干扰、保持性、磨损、坏块四类可靠性问题，分别由哪一层缓解？

**读**：`docs/design/storage_controller_design.md` §2.4/§八

**简答**：读干扰→FTL 读计数/scrub/PFA/搬移；保持性→ECC/refresh/温度预算；磨损→WL；坏块→BBT/Spare/隔离。

**展开**：
- FC 提供 ECC/CRC、per-CW 状态和 ECC 位数。
- FTL 根据趋势决定 scrub、搬移、标坏、退役。
- HIL 把最终错误映射成主机可见的 sense。
- 温度/读计数是 PFA 的重要输入。

**追问**：FC 和 FTL 在可靠性上的边界是什么？

**追问要点**：FC 负责“纠/检/报”，FTL 负责“决策”（搬移/标坏/恢复）；FC 不做介质管理策略。

---

#### 1.9 时序模式（timing mode）改变什么？主控如何选择并验证它？

**读**：`docs/design/fc_nand_design.md` §3.14

**简答**：timing mode 改 AC 参数（tRC/tREA/tWP 等），决定总线能跑多快；按电压域/器件 datasheet 选表，启动保守、确认后切高速。

**展开**：
- 主控把 ONFI 参数换算成 FMC PCC 的 Setup/Wait/Hold/HiZ。
- 启动用 mode 0，FTL 启动/恢复完成后再切 mode 5。
- 失败要回滚低速，不能让启动依赖高速。
- 验证靠读 ID/状态、压力测试/错误率，不是编译通过。

**追问**：切 mode 5 失败怎么办？

**追问要点**：先恢复低速 FMC，再把 NAND 回 mode 0；回滚失败只告警。启动/恢复路径本来就不依赖高速，所以还能继续。

### 第 2 轮：FC 层（闪存通道控制器）

#### 2.1 FC 的职责边界是什么？哪些事必须由硬件或软 FC 做，哪些留给 FTL？

**读**：`docs/design/storage_controller_design.md` §4.1；`docs/design/fc_nand_design.md` §1.2/§6.2

**简答**：FC 把“命令 + 描述符链”变成 NAND 总线时序，做 ECC/CRC/加扰/DMA/状态回写；FTL 决定访问哪些 CW、LBA→PBA、GC/映射。

**展开**：
- FC 必须做：命令/地址/数据时序、ECC/CRC/加扰、DMA、per-CW 状态/ECC 回写。
- FTL 必须做：L2P、GC/WL、BBT、journal/checkpoint、读恢复决策。
- 边界：FTL 不碰寄存器/时序，FC 不做 L2P/GC。
- 本仓 FC 是软件实现，但接口语义按硬件 FC 设计。

**追问**：如果让 FC 直接做 L2P，会带来什么后果？

**追问要点**：硬件要维护映射表/GC 策略，复杂度和灵活性都变差；主流把映射留在 FTL/固件，FC 只做执行。

---

#### 2.2 三套地址 LBA / PBA / PAA 各属于谁？为什么不能混用？跨边界只允许在哪里转换？

**读**：`docs/design/fc_nand_design.md` §2.2/§2.3；`docs/design/ftl_design.md` §2.4

**简答**：LBA 是主机逻辑地址，PBA 是系统物理地址（含 ch/ce/lun/block/page/plane/cw），PAA 是芯片阵列地址（无 ch/ce，字段序不同）。

**展开**：
- LBA 由主机/HIL 使用；PBA 是 FTL 内部坐标；PAA 是 FC 对器件发命令用的地址。
- 混用会静默算错地址：字段序/位宽/归属都不同。
- 跨层只允许 FTL 边界的 PBA→PAA 单一漏斗。
- 现场手写位操作 = 缺陷（C9）。

**追问**：为什么 PBA 和 PAA 的字段序要故意不同？

**追问要点**：PBA 要适配系统拓扑和 FTL；PAA 必须遵守器件 datasheet 的行/列地址编码。两者是不同语义，不能为了“看起来一样”而合并。

---

#### 2.3 一个 CW 里 META / CRC / USER / ECC parity 如何布局？为什么这个布局决定了很多上层设计？

**读**：`docs/design/fc_nand_design.md` §2.4/§2.5

**简答**：528 B CW = META 4 B + CRC 4 B + USER 512 B + parity 8 B；ECC 覆盖 META+CRC+USER，CRC 覆盖 USER。

**展开**：
- META 记录本 CW 的扇区 LBA，可用于 P2L/全盘重建。
- CRC 抓数据通路错误和 ECC 误纠；CRC 本身由 ECC 保护。
- 8 B parity 定 ECC 强度；flat CW 编号让位图/描述符简单。
- 布局决定了元数据恢复、CRC 覆盖范围和 upper layer 的地址模型。

**追问**：为什么 CRC 字段不自我覆盖？

**追问要点**：CRC 覆盖 USER 即可检测用户数据错误；CRC 字段本身由 ECC 保护。若 CRC 覆盖自己，会形成自指，没有额外检测能力。

---

#### 2.4 描述符链执行模型如何表达「读哪些 CW、写到哪里、完成后通知谁」？

**读**：`docs/design/storage_controller_design.md` §4.3；`docs/design/fc_nand_design.md` §3.3/§3.5

**简答**：命令对象持 ch/ce/lun/PAA/方向/ECC 模式；描述符逐 CW 给出 buffer、CW 位图、状态/ECC 回写；完成后 FC 写 per-CW 状态并触发完成。

**展开**：
- 命令对象：方向、地址、ECC 模式、链头。
- 描述符：CW/PAA、数据 buffer、CW 位图、状态/ECC 计数。
- 完成：per-CW 状态 + 命令级聚合，回写到描述符/完成队列。
- FTL 构链，FC 执行，HIL 收完成。

**追问**：为什么描述符要自带 per-CW 状态，而不是只报命令级成败？

**追问要点**：NAND/ECC 错误是 per-CW 的；没有 per-CW 状态，FTL 无法定位坏 CW、做读恢复或精确标坏，只能整命令重试。

---

#### 2.5 命令、描述符、数据缓冲分别归谁？为什么「池满」不能作为正确性判据？

**读**：`docs/design/fc_nand_design.md` §3.2；规则 C12

**简答**：命令、描述符、数据 buffer 各有唯一 owner/生命周期；池满只是资源压力，不是正确性判据。

**展开**：
- 池：命令池、描述符池、数据 buffer 池；分配/释放要配对。
- 释放后不得再访问；double free/泄漏会静默破坏。
- 正确性靠不变量/账本/负例，不靠“池满/越界”这种晚期症状。
- C12：能用状态不变量直接判错，就不要用池满做代理。

**追问**：怎么构造一个“池满但正确性已经坏了”的负例？

**追问要点**：故意泄漏一个 buffer，让池提前满；如果系统只报“池满”而不报泄漏，说明判据没有区分力。用账本/引用计数抓真因。

---

#### 2.6 队列 + 门铃 + 完成这套骨架在 FC 内部如何体现？与 HIL 的队列有何不同？

**读**：`docs/design/storage_controller_design.md` §6.2；`docs/design/fc_nand_design.md` §3.4/§3.5

**简答**：FC 内部有提交/完成队列、调度器和命令链；HIL 的队列是主机协议队列（BOT 单命令或 NVMe SQ/CQ）；FC 队列是设备内部执行队列。

**展开**：
- 两者都体现“提交-完成解耦”，但 tag/语义/深度不同。
- HIL 队列面向主机命令；FC 队列面向 NAND 命令/描述符链。
- FC 调度器决定先跑哪条链、哪个 die/plane。
- 完成回写 per-CW 状态，再由 FTL/HIL 聚合。

**追问**：为什么 HIL 的队列不能直接当 FC 队列用？

**追问要点**：host 命令可能拆成多个子请求/多条 FC 链；完成语义、tag 空间、错误映射都不同。直接复用会混淆所有权和完成配对。

---

#### 2.7 数据路径上 ECC 编解码、加扰、CRC 的先后顺序是什么？各自防什么错误？

**读**：`docs/design/storage_controller_design.md` §4.4~§4.6；`docs/design/fc_nand_design.md` §3.6

**简答**：写：META→CRC→加扰→ECC→NAND；读：ECC→解扰→CRC→META。ECC 纠随机位错，CRC 抓数据通路/误纠，加扰均衡图案。

**展开**：
- 加扰在 ECC 前，parity 不参与加扰。
- CRC 覆盖 USER，检测 ECC 误纠和数据通路错误。
- ECC 覆盖 META+CRC+USER，纠正随机位错。
- 顺序反了会白做或漏检。

**追问**：为什么加扰不能放在 ECC 之后？

**追问要点**：parity 在 ECC 后生成；如果加扰 parity，解码前无法恢复，且会破坏 ECC 的码字结构。加扰必须在编码前。

---

#### 2.8 DMA 与 PIO 的取舍是什么？换平台时哪部分必须重写？

**读**：`docs/design/storage_controller_design.md` §4.7；`docs/design/fc_nand_design.md` §3.9

**简答**：DMA 适合整页/多段大数据，省 CPU；PIO 适合状态/Feature/小传输；换平台时 FMC/MDMA/时序/缓存维护要重写。

**展开**：
- DMA：高吞吐、低 CPU，但要处理 cache 一致性/对齐/完成。
- PIO：简单、低延迟，适合短传输。
- 本仓页数据走 MDMA，短传输走 PIO。
- 上层描述符/命令语义可保持，底层后端要替换。

**追问**：DMA 场景下为什么必须清 cache？

**追问要点**：CPU 写的数据可能还在 D-Cache，DMA 读到旧内存；DMA 写回后 CPU 也可能读到旧 cache。要 clean/invalidate 或用 non-cacheable 缓冲。

---

#### 2.9 NAND UOP 引擎与 FMC 后端如何分工？软件 FC 与真实硬件 FC 的对应关系是什么？

**读**：`docs/design/fc_nand_design.md` §3.8/§3.9/§6.3

**简答**：UOP 引擎把 ONFI 命令序列拆成状态机步骤，FMC 后端负责寄存器/时序/DMA；软件 FC 用 C 复现硬件 FC 的描述符/队列/ECC/CRC。

**展开**：
- UOP：命令/地址/数据/等待/状态检查。
- FMC 后端：PCC 时序、GPIO/片选、MDMA。
- 真实硬件 FC 会把描述符执行、ECC、DMA 下放。
- 稳定契约是命令/描述符/状态，不是具体实现。

**追问**：如果给你真实硬件 FC，哪些代码可以删？

**追问要点**：软件 ECC/CRC/描述符执行/时序等待可以下放；FTL 的映射/GC/调度和 HIL 的协议层保留。接口字段保持不变。

---

#### 2.10 FC 层最容易出现的两类静默失效是什么？各举一个本仓的守卫或证据判据。

**读**：`docs/design/fc_nand_design.md` §8.C；`CLAUDE.md` §三

**简答**：两类是“静默失效”（CRC 恒通过、状态字节丢弃、plane 数组未填）和“判据无区分力”（断言恒真、只验一条就宣称全验）。

**展开**：
- 静默失效：跑通/零告警，但功能从未生效。
- 判据无区分力：断言恒真，或只测一条路径。
- 守卫：per-CW 状态/ECC 计数、位图自洽、负例注入、上板证据。
- 不能只看“跑通/零告警”。

**追问**：举一个你项目里的静默失效风险，并构造负例。

**追问要点**：例如状态字节丢弃：故意注入 FAIL/FAILC，若上层仍报成功，说明状态没生效。负例必须让错误路径真的执行，而不是只看返回值。

### 第 3 轮：FTL 映射与元数据

#### 3.1 为什么需要 FTL？如果 NAND 可以原地覆写，FTL 还需要保留哪些功能？

**读**：`docs/design/ftl_design.md` §1.1

**简答**：FTL 解决异地更新：L2P 映射、空间管理（GC/WL）、坏块、掉电恢复、写缓冲；如果 NAND 能原地覆写，映射/GC 需求会大幅下降。

**展开**：
- 地址映射：LBA→PBA/PAA，主机不用知道物理位置。
- 空间管理：GC、WL、OP、坏块替换。
- 可靠性：journal/checkpoint、read recovery、ECC 趋势。
- 如果可原地覆写，映射和 GC 变简单，但坏块/WL/ECC/掉电一致性仍在。

**追问**：如果 NAND 可原地覆写，FTL 最不需要哪部分？

**追问要点**：最不需要 L2P 映射和 GC 的大规模搬移；但坏块管理、WL、ECC/恢复仍然需要，只是形态更简单。

---

#### 3.2 映射粒度有哪些主流方案（块级、页级、混合、CW 级）？本仓为什么选 CW 级页映射？代价是什么？

**读**：`docs/design/ftl_design.md` §1.6；`docs/design/controller_target_features.md` ADR-1

**简答**：块级表小、WAF 高；页级表大、WAF 低；混合用 log block 折中；本仓选 CW 级页映射，IU=1 CW，表 4 MiB，换取低 WAF。

**展开**：
- 块级：映射表小，但小块内更新要整块搬移，WAF 高。
- 页级：映射到页/CW，WAF 低，但表大、需要 cache。
- 混合：数据块走块映射，log block 吸收随机写。
- 本仓容量小、要低 WAF，接受表在 NAND + region cache 的代价。

**追问**：CW 级映射的代价是什么？

**追问要点**：表更大（4 MiB）且不能全放 SRAM，需要 region cache、miss 延迟、脏行回写和 journal/checkpoint；元数据复杂度上升。

---

#### 3.3 L2P 表放 DRAM、放 NAND、还是用主机内存缓冲（HMB）？DRAM-less 的 region cache 如何工作？

**读**：`docs/design/ftl_design.md` §1.2/§3.5；`docs/design/controller_target_features.md` ADR-2

**简答**：DRAM 全表低延迟但成本高；NAND 全表 + SRAM cache 是 DRAM-less；HMB 借主机 DRAM 做 cache，需要主机支持。

**展开**：
- 本仓 64 region × 2 KiB = 128 KiB cache，覆盖 16 MiB 逻辑空间。
- 命中直接读 entry；miss 读 NAND region，脏行回写 + journal。
- CLOCK 替换，开销小，适合 SRAM。
- HMB 适合可重建的映射 cache，不适合唯一副本。

**追问**：为什么 HMB 不能放 journal 的唯一副本？

**追问要点**：HMB 在主机掉电/复位时可能丢失；journal 的唯一副本必须在本设备可恢复的介质上，否则掉电后无法重建。

---

#### 3.4 L2P cache 命中、未命中、脏行回写的完整路径是什么？CLOCK 替换为什么适合本仓？

**读**：`docs/design/ftl_design.md` §3.5/§4.6；ADR-5

**简答**：命中直接读 entry；miss 选 victim（CLOCK），脏行先回写/记 journal，再读 region；CLOCK 用引用位做 second-chance，开销小。

**展开**：
- 命中：查 cache line，返回 L2P entry。
- miss：分配 line，evict victim；脏行回写并记 journal。
- 读 region 到 cache，更新查找结构，返回 entry。
- CLOCK 近似 LRU，适合 SRAM/扫描型访问。

**追问**：脏行回写时掉电怎么办？

**追问要点**：回写前/后都要有 journal/checkpoint 保证可恢复；program-before-map 和幂等恢复。未完成的回写不能留下“目录已更新但数据未落盘”的状态。

---

#### 3.5 元数据目录为什么把 append 与 commit 分离？live 位图解决什么问题？启动时如何 lookup？

**读**：`docs/design/ftl_design.md` §3.6

**简答**：append 先写新映射/日志，commit 原子更新目录，使新位置生效；live 位图标记有效 region，供 GC/恢复；启动 lookup 走目录→region→entry。

**展开**：
- append/commit 分离让写路径不必每次原子更新整张目录。
- live 位图记录哪些 region 有有效数据，GC 用它选 victim。
- 启动：读目录 → 定位 region 位置 → 读 region → 建 L2P entry。
- commit 失败/掉电时，旧目录仍指向旧数据，避免半更新。

**追问**：append 了但没 commit，掉电后会发生什么？

**追问要点**：新映射不可见，旧映射仍有效；未 commit 的数据可能成为孤儿/无效页，由 GC 回收。恢复不能把半成品当有效。

---

#### 3.6 Journal 与 Checkpoint 各解决什么问题？为什么是「全量快照 + 增量日志」？截断顺序为什么重要？

**读**：`docs/design/ftl_design.md` §3.7/§3.8

**简答**：journal 记增量，checkpoint 做全量快照；全量+增量让恢复时间/空间有界；checkpoint 必须先持久化，才能截断 journal。

**展开**：
- journal：WAL，记录 checkpoint 之后的映射更新。
- checkpoint：全量映射/状态快照，限制 journal 长度。
- 截断顺序反了会丢 checkpoint 之后的更新。
- 恢复：加载 checkpoint → 回放 journal → 校验。

**追问**：checkpoint 写一半掉电怎么办？

**追问要点**：旧 checkpoint 仍有效，journal 保留；新 checkpoint 用版本/epoch 标记，只有完整写完才切换。恢复时选最新完整版本。

---

#### 3.7 「先编程后映射」（program-before-map）保证了什么？哪些顺序反了会丢数据？

**读**：`docs/design/ftl_design.md` §3.7/§3.14

**简答**：先写数据页，成功后才更新 L2P/journal；反了会把 LBA 映射到未写/写失败的页，读回旧数据或垃圾。

**展开**：
- 数据页失败 → L2P 不动，旧映射仍有效。
- 数据页成功 → 更新 L2P + journal，保证映射指向有效页。
- journal 先于内存 L2P、checkpoint 先于 journal 截断。
- 每个掉电窗口都要能恢复。

**追问**：为什么不能先改 L2P 再写数据？

**追问要点**：写失败/掉电后 L2P 指向未写页，读回垃圾；旧数据可能已被覆盖/无效，无法回退。program-before-map 是避免“映射先行”的关键顺序。

---

#### 3.8 掉电恢复如何重建 L2P？Checkpoint、Journal、全盘扫描各在什么时候使用？

**读**：`docs/design/ftl_design.md` §3.14/§4.3

**简答**：正常启动加载 checkpoint → 回放 journal → 校验；journal/checkpoint 损坏或介质版本不符时，做全盘扫描/重建。

**展开**：
- checkpoint 提供基线映射和状态。
- journal 回放 checkpoint 之后的增量。
- 全盘扫描读 META，反查 L2P，最慢但兜底。
- 介质版本/拓扑不符可能触发格式化。

**追问**：全盘扫描什么时候必须用？

**追问要点**：journal/checkpoint 丢失或损坏、L2P 日志区失效、介质版本/拓扑变化导致无法信任元数据时；它是最后兜底。

---

#### 3.9 分配器、BST、Super Block 如何配合？Free / OP / Spare / Closed 为什么分池？三级水位如何影响 GC？

**读**：`docs/design/ftl_design.md` §3.9；ADR-6/ADR-9

**简答**：allocator 从 Free/OP/Spare/Closed 池分配；BST 记录块状态/有效 CW/擦除/读计数；SB 跨 plane 条带；分池防止坏块/OP 被宿主写占用，水位触发 GC。

**展开**：
- Free：可用块；OP：性能/寿命预留；Spare：坏块替换；Closed：已写满待 GC。
- BST 是块状态/计数真值；SB 是写入条带单元。
- 水位低触发普通/紧急 GC，保证写不失败。
- 分池避免容量无声流失。

**追问**：为什么 OP 和 Spare 不能混在一个池里？

**追问要点**：OP 是性能和寿命预算，Spare 是坏块替换；混用会让坏块吃掉性能 OP，或 GC 吃掉替换余量，容量/性能不可解释。

---

#### 3.10 PBA 与 PAA 为什么只允许在单一漏斗转换？现场手写位操作会出什么问题？

**读**：`docs/design/ftl_design.md` §2.4；规则 C9

**简答**：PBA/PAA 字段序和归属不同，手写位操作容易写出“合法但错误”的地址；只允许在 FTL 边界用 helper 转换。

**展开**：
- 字段位宽/顺序不同，写反仍可能落在合法值域。
- 编译和断言都不报，表现为静默访问错页。
- 单一漏斗 + 具名字段结构体，把错误变成编译错误。
- 用地址随机/负例测试覆盖。

**追问**：怎么构造一个“地址写反但测试仍通过”的负例？

**追问要点**：把 page/plane 字段互换，构造两个不同地址；如果测试只校验“命令成功”而不校验读回数据，就会漏掉。必须做地址随机 + 数据比对。

---

#### 3.11 介质布局版本不匹配时如何处理？为什么不能「兼容着用」？

**读**：`docs/design/ftl_design.md` §2.5/§4.1

**简答**：版本不匹配时首启格式化；旧/新元数据布局字段含义不同，强行兼容会静默误读。

**展开**：
- 版本号 + 拓扑哈希标记介质布局。
- 不匹配可能来自固件升级、die 数/拓扑变化。
- 格式化是破坏性的，但比静默损坏安全。
- 升级路径要做数据迁移或明确告知。

**追问**：什么情况下可以“兼容读取”而不格式化？

**追问要点**：只有布局字段含义/偏移/版本完全兼容，且能从旧布局安全映射到新布局时；否则宁可拒绝/格式化，不要猜。

### 第 4 轮：GC、磨损均衡、坏块与读恢复

#### 4.1 GC 的触发条件、受害者选择、有效页迁移、回收收益如何计算？

**读**：`docs/design/ftl_design.md` §3.12

**简答**：Free 低于水位、写路径紧急或后台周期触发；victim 按有效页少/收益高/年龄选；迁移有效页→更新映射→擦除→归还 Free。

**展开**：
- 触发：水位、紧急 GC、后台配额。
- victim：有效页少、擦除次数、年龄、冷热。
- 迁移：读有效页→写新页→改 L2P/journal。
- 收益 = 释放空间 − 搬移成本；避免 GC 风暴/前台饥饿。

**追问**：为什么不能只按“有效页最少”选 victim？

**追问要点**：还要看搬移成本、擦除次数、冷热和 QoS；只看有效页少可能反复搬热数据，WAF 和磨损更差。

---

#### 4.2 写放大（WAF）的定义与来源是什么？预留空间（OP）为什么能降低 WAF？10% OP 的取舍是什么？

**读**：`docs/design/storage_controller_design.md` §5.8；`docs/design/controller_target_features.md` ADR-8

**简答**：WAF = NAND 写入 / 主机写入；GC 搬移、元数据、SLC folding、非对齐是主要来源；OP 降低 victim 有效比例，从而降低 WAF。

**展开**：
- GC 搬有效页是最大来源；OP 让 GC 更容易找到低有效页。
- 元数据/journal/checkpoint 也计入 NAND 写入。
- 10% OP 是容量 vs 性能/寿命的取舍。
- WAF 降低 → 寿命提升、稳态 QoS 更好。

**追问**：为什么 WAF 不是 1 就说明设计有问题？

**追问要点**：GC/元数据必然带来额外写入；WAF=1 只在不更新、不 GC 的理想场景。实际要看稳态 WAF 和 OP/工作负载。

---

#### 4.3 动态磨损均衡与静态磨损均衡的区别是什么？本仓何时搬移冷数据？

**读**：`docs/design/ftl_design.md` §3.11；ADR-7

**简答**：动态 WL 搬移高擦除块的数据到低擦除块；静态 WL 定期搬冷数据，防止冷块长期不动；本仓用擦除计数/温度分区/后台迁移。

**展开**：
- 动态：写路径顺带均衡，成本低。
- 静态：后台搬冷数据，覆盖长期不更新的块。
- 本仓热冷双 open SB + 擦除计数。
- 目标是最坏擦除次数可控，而不是平均值好看。

**追问**：静态 WL 为什么可能增加 WAF？

**追问要点**：搬冷数据本身是额外 NAND 写入；要用低频率/低配额做，换取寿命均衡，不能无限搬。

---

#### 4.4 出厂坏块、运行期坏块、Block Sparing 各在何时介入？坏块表（BBT）如何持久化？

**读**：`docs/design/ftl_design.md` §3.10；ADR-11

**简答**：出厂坏块在 OOB 标记，扫描时先读后擦；运行期操作失败且重试无效→标坏/隔离/搬移；Block Sparing 用 Spare 替换；BBT 多副本持久化。

**展开**：
- 出厂扫描：读厂商坏块标记，建立 BBT。
- 运行期：program/erase/read 失败 + 重试仍失败 → 标坏。
- 坏块不得回 Free Pool；Spare 按 plane 补充。
- BBT 多副本 + 版本/校验，掉电一致。

**追问**：坏块表掉电丢失会怎样？

**追问要点**：坏块可能被当 Free 使用，导致写失败/数据丢失；必须多副本/校验，恢复时重建或拒绝挂载。

---

#### 4.5 读恢复如何分级（重读、阈值调整、标坏、搬移）？顺序为什么这样排？预测性失效分析何时触发？

**读**：`docs/design/ftl_design.md` §3.13

**简答**：原读→read retry/阈值调整→ECC/软判决→RAID/重读→标坏/搬移；从低成本到高成本；PFA 在 ECC 位数/重试/读计数趋势变差时提前搬移。

**展开**：
- 先重读/调阈值，多数可恢复。
- 再软判决/RAID，成本更高。
- 仍失败→标坏/搬移，避免扩散。
- PFA 看趋势，不等不可纠才动作。

**追问**：为什么 PFA 要在 ECC 还能纠的时候就搬移？

**追问要点**：等到不可纠就丢数据；趋势上升说明介质退化，提前搬移/退役可以避免未来读失败和坏块扩散。

---

#### 4.6 「块状态 FREE 会说谎」是什么意思？为什么选块必须以数组为准？还有哪些状态字段不可信？

**读**：`docs/design/ftl_design.md` §5.5；`CLAUDE.md` §四

**简答**：FREE 状态可能过期/乐观（块已占用/标坏但状态未更新）；选块要以数组/BST 实际状态和 valid_count 为准。

**展开**：
- 状态字段是缓存/视图，不是唯一真值。
- 数组/BST 是块状态/计数的权威来源。
- 其他不可信：缓存标志、完成标志、统计快照。
- 用唯一闸门/账本访问器（C12）。

**追问**：为什么“状态字段 + 数组”两套坐标容易出错？

**追问要点**：两套状态各自维护，任一处漏更新就永久漏账；应只保留一个权威来源，其他字段由它派生/校验。

---

#### 4.7 GC 与前台 IO 如何协同？must-run 与工作量配额各解决什么问题？最坏读延迟如何被保护？

**读**：`docs/design/ftl_design.md` §3.4；ADR-16；`docs/design/storage_controller_design.md` §7.6

**简答**：负载档位 + token bucket 限制后台量；must-run 只放防死锁任务；读优先/每 die host 快路径；最坏读延迟由配额上限和 must-run 范围约束。

**展开**：
- 配额：限制每轮后台任务数量，防止前台被拖垮。
- must-run：不占配额、必须执行，防死锁（journal/flush/Free 兜底）。
- 读优先：host 读快路径先走。
- 监控通道利用率/队列深度/尾延迟。

**追问**：must-run 会不会破坏前台保护？

**追问要点**：会，如果滥用。must-run 必须只包含防死锁的最小集合，并且有明确上限；否则等于绕过配额。

### 第 5 轮：HIL 与主机接口

#### 5.1 HIL 做什么、不做什么？为什么请求切分放在 HIL 而不是 FTL？

**读**：`docs/design/hil_design.md` §1.3/§1.5

**简答**：HIL 把主机协议翻译成内部请求，管队列/门铃/完成、请求拆分、错误映射；FTL 管映射/GC/介质。切分放 HIL 是因为它懂协议传输边界和主机完成语义。

**展开**：
- HIL 做：命令解析、请求拆分、组提交、完成回执、sense 映射。
- HIL 不做：L2P、GC、坏块、NAND 时序。
- 切分在 HIL 让 FTL 保持协议无关。
- 一条主机命令可拆成多个 FTL 子请求。

**追问**：如果把请求拆分放 FTL，会有什么问题？

**追问要点**：FTL 会被迫理解 SCSI/NVMe 的传输边界、完成语义和错误映射，协议耦合变重；HIL 也不再是单一翻译层。

---

#### 5.2 请求对象、组提交、pending 槽、op tag 是什么关系？一条 READ 如何拆成子请求并聚合完成？

**读**：`docs/design/hil_design.md` §3/§4.3/§5.1

**简答**：请求对象对应一条主机命令；组把子请求聚合；pending 槽/op tag 跟踪在飞子操作；READ 按 chunk/LBA 拆，全部子请求完成才回 CSW。

**展开**：
- 请求对象：主机命令的上下文（LBA/长度/方向/槽）。
- 组：聚合多个子请求的完成状态。
- pending 槽/op tag：防错配、防重复完成。
- READ：子请求完成 → 组状态更新 → 全部完成 → HIL 回执。

**追问**：为什么需要组，而不是每个子请求单独回执？

**追问要点**：主机只认一条命令的完成；组把多个子请求聚合为一个主机完成，避免部分完成/重复 CSW，并简化错误归属。

---

#### 5.3 三级完成链是什么？每一级在什么条件下推进？为什么提交与完成必须解耦？

**读**：`docs/design/hil_design.md` §7.0/§5

**简答**：FC 命令完成 → FTL 子操作/组完成 → HIL 主机请求完成；每级有自己的状态/回调；提交与完成解耦才能流水线/异步。

**展开**：
- FC：NAND 命令/描述符完成，写 per-CW 状态。
- FTL：子操作/组结算，更新映射/journal。
- HIL：主机请求完成，发 CSW/完成项。
- 解耦让主循环可以继续推进其他请求。

**追问**：如果提交和完成同步做，会怎样？

**追问要点**：主循环会阻塞等 NAND，饿死其他请求/通道；无法流水线，尾延迟和吞吐都会变差。

---

#### 5.4 易失写缓存（VWC）的语义：早回执、读覆盖、FLUSH 撤销各解决什么？掉电时哪些数据可能丢？FUA 如何处理？

**读**：`docs/design/hil_design.md` §6.6/§5.4

**简答**：非 FUA 写可早回执，读要能看到缓存数据，FLUSH 建立持久性屏障；掉电可能丢早回执未落盘数据；FUA 要求落介质后回执。

**展开**：
- 早回执：主机可继续发下一条，失败走 deferred error。
- 读覆盖：读必须看到尚未落盘的写数据。
- FLUSH 撤销：会话结束/异常时撤销 flush job。
- 掉电：早回执但未落盘的数据可能丢，靠 FLUSH/fsync 收口。

**追问**：FUA 和 FLUSH 的区别是什么？

**追问要点**：FUA 是单条写的持久性要求；FLUSH 是批量屏障，覆盖之前的 VWC 数据。两者都建立持久性点，但粒度不同。

---

#### 5.5 USB MSC 的 BOT 为什么只能单命令？这对队列深度和性能意味着什么？接 NVMe 时扩展点在哪？

**读**：`docs/design/hil_design.md` §6.3/§9.4；`docs/design/storage_controller_design.md` §6.2

**简答**：BOT 是 CBW→data→CSW，同一接口一次一条命令，QD=1；随机 IOPS 受主机命令串行限制，但设备内部可并行；接 NVMe 的扩展点是 HIL 前端。

**展开**：
- BOT：单命令状态机，主机不能同时发多条。
- 设备内部仍可拆子请求/多 die 并行。
- 性能上限受 host 命令串行和 USB 全速限制。
- NVMe：SQ/CQ/doorbell/PRP/SGL，多队列。

**追问**：为什么 BOT 下 CDM 的 Q32T1 没有意义？

**追问要点**：BOT 同时只有一条命令在飞，QD 实际上限是 1；Q32 不会产生 32 个并发，测出来接近 0/噪声，不能代表设备随机性能。

---

#### 5.6 两级超时与拔出 / 复位：资源如何回收？为什么需要会话代次？

**读**：`docs/design/hil_design.md` §8.4/§6.7

**简答**：两级超时是主机命令超时 + 设备内部操作超时；超时后取消/回收槽/buffer/FC 命令；会话代次在 mount/umount/reset 时推进，丢弃旧会话迟到完成。

**展开**：
- 超时要尽力中止，但不能假设 NAND 立即停。
- 回收槽、buffer、FC 命令，向上报错。
- 会话代次防旧完成误配给新命令。
- 拔出/复位可能同时触发多条回收路径。

**追问**：超时后 NAND 还在跑，怎么防 double completion？

**追问要点**：完成只认 tag/槽和会话代次；超时后把槽标记为 stale/回收，迟到完成按代次丢弃，不能再次触发异步完成。

---

#### 5.7 中断与轮询如何取舍？数据面为什么常选轮询？本仓主循环如何推进？

**读**：`docs/design/storage_controller_design.md` §6.5；`docs/design/hil_design.md` §2.4

**简答**：中断低延迟但有开销/上下文；轮询可预测、吞吐高但耗 CPU；数据面常轮询完成队列，控制面可用中断。

**展开**：
- 轮询：主循环每轮检查 FC/FTL 完成，延迟可控。
- 中断：适合低频/控制事件，减少空转。
- 本仓单线程 superloop，轮询 FC/FTL；USB 回调异步。
- 混合：数据面轮询，控制面中断。

**追问**：轮询会不会浪费 CPU？

**追问要点**：会，但主控数据面通常有持续 I/O，轮询换低延迟和可预测性；空闲时可降频/中断唤醒。

---

#### 5.8 主机背压「三态返回、不内部排队」的取舍是什么？什么条件下应该排队？

**读**：`docs/design/hil_design.md` §9.2；ADR-14

**简答**：三态返回（接受/忙/错误）把背压交给上层，不无限内部排队；避免延迟膨胀/内存耗尽；只有队列有界、QoS 可保证时才排队。

**展开**：
- 不排队：控制内存/延迟，主机自己重试/排队。
- 排队：需要知道队列深度、超时、QoS。
- BOT 本身 QD=1，天然背压。
- 内部队列无界会导致尾延迟爆炸。

**追问**：为什么“内部排队”看起来吞吐更高，却可能更糟？

**追问要点**：排队把延迟藏起来，主机看到的是更长的 P99；无界队列还会吃内存、放大掉电/超时回收成本。吞吐高不等于 QoS 好。

### 第 6 轮：调度与 QoS

#### 6.1 主控为什么需要调度？没有调度会出现哪些问题？

**读**：`docs/design/storage_controller_design.md` §7.1/§7.2

**简答**：调度分配共享资源（通道/die/ECC/CPU/缓冲）给前台读写、GC/WL、元数据；没有调度会饿死读、尾延迟爆炸、GC 风暴、公平性差。

**展开**：
- 资源有限：通道、die、ECC、CPU、buffer。
- 竞争方：host 读/写、GC、WL、journal/checkpoint、重建。
- 没有调度：后台占满资源，前台 P99 失控。
- 目标：吞吐、延迟、公平、隔离。

**追问**：为什么主控调度比 OS 调度更强调“读优先”？

**追问要点**：读通常是同步/延迟敏感路径，写可以缓冲/后台化；读被饿死会直接表现为主机卡顿，尾延迟最明显。

---

#### 6.2 仲裁算法谱系（FIFO、轮询、加权、截止时间）各自适合什么场景？本仓调度器属于哪一类？

**读**：`docs/design/storage_controller_design.md` §7.3；`docs/design/ftl_design.md` §3.4

**简答**：FIFO 简单无 QoS；轮询公平；加权按权重；截止时间/EDF 保延迟；本仓是工作项池 + 优先级枚举 + 负载档位/token bucket，读优先、后台配额。

**展开**：
- FIFO：实现简单，容易 HOL。
- RR：公平，但不区分延迟。
- WFQ：按权重分配带宽。
- EDF：保截止时间，适合 QoS。
- 本仓不是完整 WFQ，而是确定性优先级 + 配额。

**追问**：为什么本仓不实现完整 WFQ？

**追问要点**：单线程/资源有限，完整 WFQ 的排队/计算开销不划算；用优先级 + token bucket 已能保证前台保护和确定性。

---

#### 6.3 读饥饿为什么重要？本仓靠什么机制避免 GC / 写把读饿死？

**读**：`docs/design/storage_controller_design.md` §7.4；`docs/design/ftl_design.md` §3.4

**简答**：GC/写占满通道/CPU，读等不到资源；本仓读优先派发、每 die host 快路径、后台 credit/must-run 限制。

**展开**：
- 读优先：host 读快路径先走。
- 后台配额：限制 GC/WL 每轮工作量。
- must-run 只放防死锁任务。
- 监控读 P99/队列等待时间。

**追问**：怎么构造一个“读被饿死”的负例？

**追问要点**：持续随机写 + 触发 GC，同时测读 P99；如果读延迟随写压力无界上升，说明读优先/配额失效。

---

#### 6.4 队列深度与并发的区别是什么？队列深度提高后瓶颈会转移到哪里？

**读**：`docs/design/storage_controller_design.md` §7.5

**简答**：QD 是在途请求数；并发是实际可并行资源；QD 超过资源只增加排队延迟，不增加吞吐；瓶颈会转到 NAND/ECC/CPU/主机接口。

**展开**：
- QD 增加：先填满并行资源，吞吐上升。
- 到瓶颈：延迟上升，吞吐饱和。
- 瓶颈可能：NAND 总线、die busy、ECC/CPU、DMA、host 接口。
- BOT 的 QD 实际是 1。

**追问**：为什么 QD 从 1 加到 32，IOPS 不线性？

**追问要点**：资源并行度有限，超过后请求排队；还有 HOL、GC、ECC 串行化，线性只在资源未饱和时成立。

---

#### 6.5 前台 IO 与后台 GC / WL 协同：配额、must-run、credit 的职责边界是什么？

**读**：`docs/design/ftl_design.md` §3.4；ADR-16

**简答**：配额 = token bucket 限后台量；must-run = 不占配额、必须执行的防死锁任务；credit = 预算；前台 host 路径优先；must-run 不能滥用。

**展开**：
- 配额：按负载档位补 credit，限制每轮后台任务。
- must-run：journal/flush/Free 兜底等，防死锁。
- credit：后台任务的预算单位。
- 边界：must-run 最小化，否则绕过前台保护。

**追问**：must-run 任务太多会怎样？

**追问要点**：等于后台绕过配额，前台读延迟被拖垮；必须只保留防死锁的最小集合，并有上限/监控。

---

#### 6.6 尾延迟从哪些地方来？如何用设计手段压低尾延迟？

**读**：`docs/design/storage_controller_design.md` §7.2/§7.6

**简答**：尾延迟来自 GC/后台干扰、L2P miss、NAND retry/ECC、DMA/队列、HOL；用读优先、后台限流、预取、隔离、准入控制压低。

**展开**：
- GC/后台：配额/must-run 限制。
- L2P miss：cache/预取/顺序检测。
- NAND/ECC：read retry、PFA、避免坏块扩散。
- 队列：避免大请求阻塞小请求/HOL。

**追问**：平均值正常但 P99 高，说明什么？

**追问要点**：说明有低频但高代价的事件（GC、miss、retry、HOL）；平均值被大量快请求拉低，必须看分布和分段耗时。

### 第 7 轮：端到端可靠性

#### 7.1 端到端保护链包含哪些层？每一层防的是「静默数据损坏」还是「可检测错误」？

**读**：`docs/design/storage_controller_design.md` §八；`docs/design/ftl_design.md` §8.C

**简答**：保护链是主机 E2E/PI → HIL CRC/协议校验 → FTL journal/checkpoint/映射校验 → FC CRC/ECC/加扰 → NAND RAID/重试；分别防静默损坏和可检测/可纠错误。

**展开**：
- E2E/PI：防主机到设备路径的错位/静默损坏。
- CRC：检测数据通路/ECC 误纠。
- ECC：纠正随机位错。
- RAID/副本：恢复整 die/CW 或元数据丢失。

**追问**：为什么每一层不能互相替代？

**追问要点**：它们防的失效不同：ECC 纠位错、CRC 检测、RAID 恢复整片、E2E 防路径错位。缺一层就有一类失效没有判据。

---

#### 7.2 ECC、CRC、RAID、副本、端到端 CRC 的区别与适用边界是什么？RAID 能否替代 ECC？

**读**：`docs/design/storage_controller_design.md` §8.2；`docs/design/fc_nand_design.md` §3.6

**简答**：ECC 纠位错；CRC 检测数据通路/误纠；RAID 恢复整 die/CW 丢失；副本保护元数据；E2E 防路径错位；RAID 不能替代 ECC。

**展开**：
- ECC 是位级纠错，RAID 是成员级恢复。
- RAID 有额外空间/写放大，且要求条带成员可重建。
- 副本适合元数据/小对象。
- E2E 需要 host/HBA/控制器共同支持。

**追问**：为什么 RAID 不能替代 ECC？

**追问要点**：CW 内部的随机位错需要 ECC 纠正；RAID 只能在整成员丢失时用其余成员重建。位错先在 ECC 层，RAID 层看不到/不该处理。

---

#### 7.3 什么是静默失效？为什么「跑通、零告警、断言全绿」不能证明功能生效？

**读**：`CLAUDE.md` §3.2；`docs/design/ftl_design.md` §8.C；`docs/design/fc_nand_design.md` §8.C

**简答**：静默失效 = 功能没生效但测试全绿；例：CRC 恒过、状态字节丢弃、plane 数组未填、断言恒真；要靠负例注入、计数器、输出对比、上板证据。

**展开**：
- 跑通只说明路径没崩，不说明功能改变输出。
- 断言可能恒真/被裁空。
- 要构造必然失败的负例。
- 记录证据：日志、计数器、板端结果。

**追问**：举一个你项目里的静默失效风险，并构造负例。

**追问要点**：例如状态字节丢弃：注入 FAIL/FAILC，若上层仍报成功，说明状态没生效。负例必须让错误路径真的执行，而不是只看返回值。

---

#### 7.4 掉电保护（PLP）通常怎么做？本仓没有掉电电容时靠什么保证一致性？

**读**：`docs/design/controller_target_features.md` §3.11；`docs/design/ftl_design.md` §3.14

**简答**：PLP 用电容维持掉电后 flush DRAM/缓存；无电容靠写穿/journal/checkpoint/顺序，限制 VWC，接受最后数据丢失但保证一致。

**展开**：
- 企业级：PLP 电容撑到 flush 完成。
- 消费级：常保留 VWC，靠 FLUSH/fsync 收口。
- 无电容：program-before-map + journal/checkpoint。
- 关键是“可恢复/不损坏”，不是“零丢失”。

**追问**：没有电容怎么向主机承诺持久性？

**追问要点**：只能承诺“FLUSH 成功后已落盘的数据持久”；VWC 下未 FLUSH 的数据掉电可能丢。协议语义要如实，不能假装有 PLP。

---

#### 7.5 错误处理阶梯：可纠错、不可纠错、介质坏、映射坏分别如何降级？主机看到什么？

**读**：`docs/design/storage_controller_design.md` §8.3；`docs/design/hil_design.md` §8.2

**简答**：可纠错→ECC 纠正；不可纠→read retry/RAID/重读搬移；介质坏→标坏/Spare；映射坏→journal/checkpoint/全盘重建；主机看到成功、恢复成功或 MEDIUM ERROR/READ ERROR。

**展开**：
- 可纠错：透明纠正，可能记录 ECC 位数。
- 不可纠：重试/RAID/搬移，仍失败则报错。
- 介质坏：标坏、替换、隔离。
- 映射坏：重建映射，必要时格式化。

**追问**：不可纠错误什么时候应该报给主机，而不是继续重试？

**追问要点**：重试有成本/时限；超过预算或确认介质坏就应上报，避免主机无限等待。错误语义要可解释。

---

#### 7.6 telemetry / SMART 应观测哪些量？如何从 ECC 趋势判断介质退化？

**读**：`docs/design/controller_target_features.md` §3.13/§4.15

**简答**：观测 ECC 位数/重试次数、P/E 失败、坏块、WAF、GC、温度、队列/延迟、磨损；ECC 位数/重试趋势上升→PFA 提前搬移/scrub。

**展开**：
- ECC 位数分布/最大值/趋势。
- read retry 次数、program/erase 失败。
- 坏块数、Spare 余量、WAF、GC 次数。
- 温度、队列深度、P99 延迟。

**追问**：为什么单看“平均 ECC 位数”不够？

**追问要点**：平均值掩盖长尾；要看最大值/高分位数/趋势，局部坏块或退化块的 ECC 位数才是有用信号。

### 第 8 轮：取舍复盘与迁移

#### 8.1 ADR-1~18 中哪三条最接近行业主流？哪三条是「本仓自拟」或「平台受限」？

**读**：`docs/design/controller_target_features.md` §8

**简答**：较接近主流的是页/CW 级映射、NAND 全表 + SRAM cache、FTL 经 FC 访问 NAND、Super Block、Free Pool/水位、后台配额；较受限的是不实现 RAID、不做 SLC cache、多 LUN 范围有限、软件 FC 构链、单 FTL。

**展开**：
- 主流：页级映射、DRAM/DRAM-less + cache、分层、GC/WL/BBT、后台配额。
- 本仓自拟/受限：软件 FC、单 FTL、无 RAID、无 SLC cache、多 LUN 未充分验证。
- 回答时先讲主流，再讲本仓为什么裁剪。
- 不要把所有 ADR 都说成行业标准。

**追问**：哪一条 ADR 最像“学习平台妥协”？

**追问要点**：单 FTL + 软件 FC 最像学习平台妥协：主流可能是多核/多实例 + 硬件 FC；本仓用单线程/软件模拟换取可理解性。

---

#### 8.2 软件 FC 与真实硬件 FC 的接口判据是什么？哪些字段必须跨入硬件？

**读**：`docs/design/fc_nand_design.md` §6.2

**简答**：跨入硬件的应是命令语义/描述符字段（PAA、CW 位图、buffer、方向、ECC 模式、状态/ECC 回写），而不是 L2P/GC 策略；硬件只执行，不做映射决策。

**展开**：
- 硬件需要知道：地址、方向、数据 buffer、CW 位图、ECC 模式。
- 硬件回写：per-CW 状态、ECC 位数、完成。
- 硬件不需要知道：L2P、GC、WL、坏块策略。
- 字段要能自洽校验（META 低位与 PAA plane/cw）。

**追问**：为什么 L2P/GC 不能下放到 FC？

**追问要点**：它们是策略/软件决策，变化频繁；硬件固化会失去灵活性。主流把映射/GC 留在 FTL，FC 只做执行。

---

#### 8.3 本仓与真实主控的差距中，哪些是平台限制，哪些是设计缺口？

**读**：`docs/design/controller_target_features.md` §6.2/§6.3

**简答**：平台限制是无 DRAM、无硬件 ECC/FC、单通道、USB 全速/BOT；设计缺口是 RAID 未实现、多 LUN 未充分验证、无 SLC cache、无 NVMe。前者是“做不到”，后者是“没做/没验”。

**展开**：
- 平台限制：硬件资源/接口决定，换平台才能解。
- 设计缺口：本仓选择/时间/验证不足，可以后续补。
- 要分开说，不能把“没做”说成“做不到”。
- 用台账/上板记录支撑。

**追问**：哪个差距最影响性能？

**追问要点**：短期是 BOT QD=1 和软件 ECC/单线程 CPU；长期是硬件 FC/多通道/DRAM。要按工作负载看瓶颈。

---

#### 8.4 如果换成 NVMe 主机接口，HIL、FTL、FC 各需要改什么？哪些层可以不变？

**读**：`docs/design/hil_design.md` §9.4；`docs/design/storage_controller_design.md` §6.2

**简答**：HIL 换前端（SQ/CQ/doorbell/PRP/SGL、命令解析、完成/错误映射）；FTL 基本不变（队列更深、多 namespace 可选）；FC 不变（同一 NAND）；稳定层是 FTL 映射/GC 和 FC 执行。

**展开**：
- HIL：NVMe 命令集、队列、doorbell、PRP/SGL、完成项、错误映射。
- FTL：请求入口/完成语义可能变，映射/GC/恢复不变。
- FC：NAND 命令/描述符不变。
- 验证：NVMe 一致性、队列压力、超时/复位。

**追问**：为什么 FTL 可以基本不变？

**追问要点**：FTL 处理的是逻辑请求/映射/介质管理，不依赖主机协议；HIL 把 NVMe 翻译成同样的内部请求即可。

---

#### 8.5 如果换成 TLC 且容量更大，哪些 FTL 设计需要重估？

**读**：`docs/design/controller_target_features.md` §5；`docs/design/ftl_design.md` §7

**简答**：TLC 需要更强 ECC/LDPC、read retry/软判决、PFA/read scrub、SLC cache、更多 OP、更慢 tPROG、更高 WAF/热；映射/cache 大小、GC/WL 策略要重估。

**展开**：
- ECC：BCH t=4 不够，转 LDPC/软判决。
- 读恢复：更多 retry 档位、PFA/scrub 更积极。
- 写路径：SLC cache/更多 OP、GC/WL 更重。
- 容量：映射表更大，cache 策略/DRAM/HMB 要重算。

**追问**：为什么 TLC 更容易出现读干扰/保持性问题？

**追问要点**：每 cell 级数更多、阈值窗口更窄，同样漂移更容易跨过判定边界；需要更强 ECC/retry/scrub 和温度管理。

---

#### 8.6 如果让你评审一个新主控设计，你会按什么 checklist 提问？

**读**：`docs/design/storage_controller_design.md` §十一

**简答**：按工作负载/QoS、容量/OP、映射粒度/表位置、GC/WL、掉电恢复、ECC/retry、主机接口/队列、PLP、telemetry、验证/负例、成本/功耗/热来问。

**展开**：
- 需求：工作负载、延迟/吞吐、寿命、成本。
- 架构：映射、cache、GC/WL、ECC/RAID。
- 可靠性：掉电、读恢复、坏块、PFA。
- 验证：负例、注入、上板证据。
- 运行：telemetry、功耗、热。

**追问**：哪个问题最能暴露设计是否真的想清楚？

**追问要点**：掉电恢复和“判据是否有区分力”。能说清每个掉电窗口 + 负例，通常说明设计和验证都扎实。

---

#### 8.7 用本仓一个具体风险或缺陷说明「判据没有区分力」，并构造一个负例。

**读**：`docs/design/known_open_items.md`；规则 C7/C8

**简答**：例如断言恒真、CRC 恒通过、只验一条就宣称全验；构造负例：注入位错/状态失败/池满，若测试仍过，说明判据无区分力。

**展开**：
- 判据要能失败；先构造必然失败的负例。
- 断言守结构上不可能的状态时，先修唯一建立点。
- release 要有运行期拒绝，不能只靠 debug 断言。
- 结论登记台账，证据可复现。

**追问**：怎么证明一个断言不是恒真？

**追问要点**：构造一个必然让它失败的负例；如果无法构造，说明它可能恒真/无意义。修唯一建立点，而不是到处补断言。

---

#### 8.8 用 5 分钟讲清「一条写请求从主机到 NAND 再回来」，列出必经的 10 个关键决策点。

**读**：`docs/design/ftl_design.md` §4.5；`docs/design/hil_design.md` §7.2；`docs/design/fc_nand_design.md` §4.2

**简答**：10 个决策点：主机命令解析/拆分、准入/队列、L2P 查找、写缓冲/分配、GC/空间、FC 构链、ECC/CRC/加扰、NAND 编程/状态、完成/错误、映射/journal/checkpoint + HIL 回执。

**展开**：
- ① 解析/拆分：LBA、长度、方向、FUA。
- ② 准入/队列：槽、组、背压。
- ③ L2P 查找：命中/miss、旧映射。
- ④ wbuf/分配：攒页、选 SB/die。
- ⑤ GC/空间：Free 水位、紧急 GC。
- ⑥ FC 构链：PAA、CW 位图、buffer。
- ⑦ ECC/CRC/加扰：写路径编码。
- ⑧ NAND 编程/状态：tPROG、FAIL/FAILC。
- ⑨ 完成/错误：per-CW 状态、deferred error。
- ⑩ 映射/journal/checkpoint + HIL 回执。
- 每个点都要说清“失败/掉电会怎样”。

**追问**：哪两个点最容易混淆、也最值得继续往下追问？

**追问要点**：④/⑤（分配与 GC）和 ⑨/⑩（完成与入账顺序）。它们直接关联 WAF、尾延迟和掉电一致性，容易继续往下钻。

## 第一部分自测记录

> 详细回答见各题；本表只记录自测结果与差距。「对照结论」写 对 / 半对 / 错，
> 答错的题在「待追问」写清缺口。

| 轮次 | 题号 | 我的答案（关键词） | 对照结论 | 自评 | 待追问 |
|---:|---|---|---|---|---|
| 0 | 0.1 |  |  |  |  |
| 0 | 0.2 |  |  |  |  |
| 0 | 0.3 |  |  |  |  |
| 1 | 1.1 |  |  |  |  |
| 1 | 1.2 |  |  |  |  |
| 1 | 1.3 |  |  |  |  |

## 第二部分：核心要点速查（含分层解答）

> **用法**：遮住答案先自答；再看「简答」核对；最后读「展开」「追问」「追问要点」。
> 项目题（C 卷）必须能落到本仓文档、代码或实测证据；未上板就写未上板。
> 协议题以规范原文为准（ONFI、NVMe、T10 SBC、MT29F4G08 datasheet）；本卷给的是要点口径，
> 不是规范替代品。

**追问链入口**：链 1 可靠性、链 2 DRAM-less、链 3 写路径、链 4 读恢复、链 5 GC/WAF、
链 6 FC 数据路径、链 7 HIL/VWC、链 8 调度、链 9 坏块、链 10 NVMe、链 11 设计题、
链 12 项目复盘。

**目录**：
- 卷 A 基础与协议（A1~A30）：NAND 物理、ONFI、ECC/CRC、NVMe/SATA/eMMC/UFS、可靠性概念。
- 卷 B 定量与设计（B1~B20）：表大小、带宽、WAF、Little's law、GC/掉电/PLP、设计题。
- 卷 C 项目与调试（C1~C20）：项目复盘、故障排查、测试证据、设计取舍。

**复习节奏**：
- 第 1 天：卷 A + 项目 2 分钟概述；每道题能说「一句话 + 三点展开」。
- 第 2 天：卷 B 的 B1~B9 + 项目 3 个复盘案例（bug、掉电、性能）。
- 第 3 天：卷 C + 3 次自测（快问快答 / 项目复盘 / 设计题）。

**年代 / 来源标签**：
- **【稳定基础】** 多年不变的机制：队列/门铃/完成、L2P/GC/WL/BBT、ECC/CRC、journal/checkpoint。
- **【当前主流】** 2026 年常见形态：NVMe 2.x、PCIe 5/6、LDPC、3D TLC/QLC、ONFI 5.x/Toggle 5.x、
  UFS 4.x、USB4、ZNS/FDP/HMB、PLP。
- **【本仓 / 旧平台】** BOT、异步 ONFI mode 5、BCH t=4、4Gb SLC、单通道、软件 FC。

**2026 主流快照（先对齐）**：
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

**追问要点**：擦除单位大是为了降低外围电路/成本，擦除是整块恢复；块内还有有效页时，GC 先把有效页搬到新块，再擦除整块。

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

**追问要点**：TLC 一个 wordline 的 LSB/CSB/MSB 共享 cell，写上层页会扰动下层页，掉电可能一起坏；QLC 级数多、窗口窄、写慢/寿命低，随机写 WAF/GC 压力大。

#### A3. 什么是 paired page？

**简答**：一个 wordline 的多个逻辑页共享同一批 cell；写上层页会扰动下层页的阈值，
掉电可能把下层页一起写坏。

**展开**：
- MLC 分 lower/upper；TLC 分 LSB/CSB/MSB；编程顺序通常从低页到高页。
- paired-page corruption：上层页编程中断，下层页可能不可读。
- 主控对策：掉电恢复时检查/重写配对页；映射日志先落盘；关键元数据避免高风险顺序。
- 常见追问：为什么不能简单按页追加写？因为页间有物理耦合。

**追问**：TLC 写一个 wordline 的顺序是什么？掉电后怎么判断下层页是否可靠？

**追问要点**：通常 LSB→CSB→MSB；掉电后读配对页/ECC，若下层页不可靠则重写或标记，恢复映射不能指向半写页。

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

**追问要点**：读操作会在隧道氧化层/邻 cell 累积干扰，读次数越多越明显；PFA 看 ECC 位数/重试次数/读计数趋势。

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

**追问要点**：列地址选页内偏移、行地址选 page/block/plane；tR 期间同 die 不能读，但可推进其他 die/channel/plane、准备下一条链。

#### A6. `70h` 状态字节的位怎么解释？

**简答**：bit6 READY、bit0 FAIL；cache program 还要看 bit5 ARDY 和 bit1 FAILC；
bit7 是 WP# 状态。

**展开**：
- READY=1 表示内部操作完成；FAIL=1 表示上一操作失败。
- FAILC 是“上一页 cache program”的失败；只看 FAIL 会把中间页失败静默当成成功。
- ARDY 表示所有内部操作完成（cache 模式）。
- 轮询状态比只等 R/B# 更完整；R/B# 只表示 ready/busy。

**追问**：FAIL=0 但 FAILC=1 怎么处理？为什么 cache program 需要额外状态位？

**追问要点**：FAILC=1 说明上一页 cache program 失败，当前页不能当成功；要回滚/重试/标记，不能只看 FAIL。cache program 的阵列结果滞后，所以需要额外状态位。

#### A7. ONFI 地址周期怎么组织？

**简答**：列地址 2 周期选页内偏移，行地址 3 周期选 page/block/plane；多周期是因为地址位宽
超过总线位宽。

**展开**：
- ONFI 用 CLE/ALE 区分命令/地址；地址在 I/O 总线上分多次锁存。
- 本器件：列 12 bit（2 周期），行 6 bit page + 11 bit block + plane bit（3 周期）。
- 地址顺序和位序必须按 datasheet；写错会静默访问错页。
- 本仓用 PAA 具名字段 + 单一转换漏斗，避免手写位操作。

**追问**：PAA 和 PBA 为什么字段序不同？plane 位在行地址的哪里？

**追问要点**：PBA 适配系统拓扑/FTL，PAA 必须遵守器件行列编码；plane 位在 PAA 行地址的特定位（本器件 BA6），不在 ch/ce 里。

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

**追问要点**：启动用保守时序避免器件未确认时跑高速失败；验证要读 ID/状态、压力测试/错误率，不能只看编译/能读。

#### A9. ECC 的纠错能力怎么表示？BCH 和 LDPC 有什么区别？

**简答**：BCH(m=13,t=4) 的母码码长 8191 bit、每个 520 B 码字最多纠 4 bit；LDPC 用软判决，
纠错更强、码率更高，但实现更复杂。

**展开**：
- 本仓实际用的是**缩短码**：数据 520 B = 4160 bit，远小于母码 8191 bit；要说清
  “m=13 是域大小，不是实际码字长度”。
- BCH 是代数码，适合确定性解码；t 越大 parity 越多、延迟越高。
- LDPC 在 TLC/QLC 的高 RBER 下更有效，需要软读/多次读。
- **主流消费/企业级 SSD 早已转向 LDPC**（硬判决/软判决）；BCH t=4 只适合低成本、
  legacy 或部分 SLC 场景，不能当行业标准讲。
- ECC 失败后还有 read retry、RAID、重读/搬移；ECC 不是唯一防线。
- 本仓软件 BCH t=4 是**【本仓/旧平台】选择**；换 TLC 必须换更强 ECC。

**追问**：BCH 的 parity 怎么估？为什么 ECC 会“误纠”？

**追问要点**：parity ≈ m×t（含缩短码修正）；ECC 超过纠错能力或译码落到错误码字时会误纠，用 CRC/PI 兜底。

#### A10. 为什么 NAND 需要加扰（scrambler）？

**简答**：加扰把用户数据白化，避免全 0/全 1 等最坏图案，均衡 cell 电平、降低 program disturb
和相关错误。

**展开**：
- 写路径：META → CRC → 加扰 → ECC；读路径：ECC → 解扰 → CRC → META。
- 种子必须可复现；本仓用 LBA 相关种子，读写一致。
- parity 不参与加扰（它在 ECC 后生成）。
- 加扰不是加密，不提供保密性。

**追问**：为什么全 0 数据对 NAND 不友好？种子丢了会怎样？

**追问要点**：全 0/全 1 让 cell 电平/编程模式集中，容易 worst-case disturb/错误；种子丢了无法解扰，读回数据不可用。

#### A11. CRC 在数据路径上防什么？

**简答**：CRC-32 覆盖 512 B 用户数据，检测数据通路错误和 ECC 误纠；CRC 本身由 ECC 保护。

**展开**：
- ECC 纠正随机位错，但有极低概率误纠；CRC 提供第二道判据。
- 本仓 CW：META 4 B + CRC 4 B + USER 512 B + parity 8 B；ECC 覆盖前 520 B。
- CRC 不替代 ECC：CRC 只能检测，不能纠错。
- 端到端 CRC 还可防主机到设备之间的错位/静默损坏。

**追问**：CRC 与 ECC 的分工？为什么 CRC 字段不自我覆盖？

**追问要点**：ECC 纠位错，CRC 检测数据通路/误纠；CRC 字段由 ECC 保护，若自我覆盖会自指、无额外检测力。

#### A12. RAID 在 SSD 里怎么做？为什么本仓不实现？

**简答**：RAID 在多个 CW/die/plane 间做 XOR 条带，坏一个成员时用其余成员恢复；
它补 ECC 的“整片失效”，不替代 ECC。

**展开**：
- 写要更新 parity，读失败时重建；有额外空间和写放大。
- 企业级常用 die-level RAID；消费级常省略。
- 本仓有代码但 `CONFIG_FC_RAID=0`，未验证，不实现。
- 要能说清：RAID 恢复的是“成员丢失”，不是“位错误”。

**追问**：RAID 重建需要什么条件？为什么 parity 更新会带来写放大？

**追问要点**：RAID 重建需要条带成员可读/可定位、parity 完整；更新 parity 要读旧数据/旧 parity 再写，带来额外写放大。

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

**追问要点**：phase tag 初始化为 0/1 取决于队列初始化，完成项写完内容再翻 phase，主机才不会读到半写项。

#### A14. PRP 和 SGL 的区别是什么？

**简答**：PRP 用物理页地址（PRP1/PRP2 + PRP list），适合本地 PCIe；SGL 用通用
scatter-gather 表，支持任意长度、keyed SGL 和 metadata，适合 fabrics。

**展开**：
- PRP 要求页对齐（首尾除外），实现简单、开销小。
- SGL 更灵活，可跨不连续缓冲，支持 NVMe-oF。
- 两者都要处理多段、对齐、长度、零长度。
- 常见追问：大 IO 怎么描述？小 IO 用什么？

**追问**：PRP list 页怎么链？SGL 的 keyed 形式解决什么？

**追问要点**：PRP list 页用 PRP2 指向 list，list 项指向数据页；keyed SGL 带 key，支持 NVMe-oF 的远程/受保护访问。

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

**追问要点**：读完成前要保证数据已写入主机缓冲、完成状态/phase 正确；中断低延迟有开销，轮询可预测，数据面常轮询。

#### A16. FUA、FLUSH、DSM/TRIM 分别是什么？

**简答**：FUA 要求本条写落介质后才完成；FLUSH 把易失写缓存刷到介质；DSM/TRIM 告诉设备
哪些 LBA 不再需要。

**展开**：
- FUA 是 per-command 持久性；FLUSH 是批量屏障。
- VWC 下普通写可早回执，FUA/FLUSH 提供持久性点。
- TRIM 让 FTL 标记无效、减少 GC 搬移；不等于安全擦除。
- 具体语义以 NVMe/SBC 规范为准；本仓实现以 HIL 文档与台账为准。

**追问**：掉电时 VWC 里已回执的数据怎么办？TRIM 后读返回什么？

**追问要点**：掉电时 VWC 已回执未落盘的数据可能丢，靠 FLUSH/fsync 收口；TRIM 后读返回值由 DLFEAT/实现决定（0/FF/报错）。

#### A17. SATA/AHCI 的 command list、FIS、PRDT、NCQ 是什么？

**简答**：AHCI 用命令列表（32 项）+ 命令表（CFIS/ACMD/PRDT）描述一条命令，主机置 PxCI，
控制器 DMA 执行，完成后清位并中断；NCQ 用 tag 支持乱序完成。

**展开**：
- FIS 是帧信息结构，承载命令/状态。
- PRDT 描述数据缓冲散列表。
- NCQ 深度通常 32，提升随机 IOPS。
- SATA 是单队列；NVMe 是多队列，这是代际差异。
- **SATA/AHCI 已退居遗留/工业/兼容场景**，数据中心和高端客户端主流是 NVMe；
  先讲它作为基础，再主动对比 NVMe 的多队列与低开销。

**追问**：AHCI 的命令表为什么要单独 DMA？NCQ 的 tag 怎么用？

**追问要点**：命令表单独 DMA 是为了让控制器取 CFIS/PRDT/ACMD 而不占 CPU；NCQ tag 用于标识/乱序完成。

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

**追问要点**：移动端多任务/高 IOPS 需要队列；UFS MCQ 类似 NVMe 多队列，eMMC CMDQ 是任务描述符，差异在总线/协议。

#### A19. SCSI sense key / ASC 是什么？BOT 和 UAS 有什么区别？

**简答**：sense key 是错误大类，ASC/ASCQ 是具体原因；BOT 是 CBW → data → CSW 的单命令
状态机，UAS 支持带 tag 的排队。

**展开**：
- 常见 sense：MEDIUM ERROR、ILLEGAL REQUEST、ABORTED COMMAND、NOT READY。
- BOT 同一接口同时只有一条命令，QD=1；UAS 用 UPIU/tag/stream 支持并发。
- 本仓 USB 全速 + BOT，所以 host 命令串行、设备内部并行。
- deferred error 是早回执后失败的上报方式。

**追问**：BOT 为什么限制性能？UAS 需要什么硬件/协议支持？

**追问要点**：BOT 单命令状态机 QD=1，限制并发；UAS 需要 USB 3.x/streams/tag 和主机/设备支持。

#### A20. 什么是 HMB？

**简答**：HMB 让 DRAM-less NVMe 主控借用主机 DRAM 做 L2P cache/元数据缓冲；它不是本地
DRAM，延迟更高、掉电不保留。

**展开**：
- 主机通过 NVMe 命令分配/释放 HMB 区域。
- 适合放可重建的映射 cache，不适合放唯一副本。
- 需要 host 驱动支持；性能取决于主机内存访问延迟。
- 与 NAND 全表 + SRAM cache 是互补关系。

**追问**：HMB 掉了怎么办？为什么不能把 journal 唯一副本放 HMB？

**追问要点**：HMB 掉了映射 cache 可重建，不能放唯一副本；journal 唯一副本必须在设备介质，否则掉电无法恢复。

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

**追问要点**：ZNS 顺序写/无设备 GC，WAF 接近 1；FDP 是标准 placement ID，multi-stream 是早期类似机制、采用有限。

#### A22. SLC cache 是什么？

**简答**：先用 SLC 模式块接收写入，提供高速突发；空闲或缓存满时把数据折叠（fold）到
TLC/QLC，再回收 SLC 块。

**展开**：
- 写命中 SLC cache 快；缓存满后要么直接写 TLC，要么触发 GC，性能下降。
- 掉电一致性：SLC cache 中的数据也要有映射/日志。
- 代价：SLC 块占用容量、增加 WAF/GC、磨损。
- 消费级常用；企业级更看重稳态。

**追问**：SLC cache 越大越好吗？掉电时怎么恢复？

**追问要点**：SLC cache 不是越大越好：占容量/增加 fold WAF/磨损；掉电要靠映射/journal，恢复后可重建/丢弃未确认数据。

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

**追问要点**：多流把冷热数据分开，GC 不反复搬冷数据，降低 WAF；无主机提示时设备用访问频率/温度推断。

#### A24. 什么是 PLP？没有电容怎么保证掉电一致性？

**简答**：PLP 用电容/超级电容在掉电后维持主控和 DRAM 一段时间，把在途数据和元数据刷到
NAND；没有电容时只能靠写穿/日志/顺序保证可恢复。

**展开**：
- 企业级 SSD 通常有 PLP；消费级常没有。
- 有 PLP：掉电后 flush DRAM 中的映射/缓存，保证已回执数据落盘。
- 无 PLP：禁用或限制 VWC，metadata 先写 NAND，journal + checkpoint，接受“最后一点数据可能丢”。
- 关键不是“不丢”，而是“可恢复、不损坏、有界”。

**追问**：PLP 电容要撑多久？没有电容怎么向主机承诺？

**追问要点**：PLP 电容要撑到 flush 完成（毫秒级，按 worst-case 算）；无电容只能承诺 FLUSH 后的持久性，VWC 未 FLUSH 可能丢。

#### A25. 什么是端到端数据保护（E2E / DIF / PI）？

**简答**：端到端保护在主机和存储设备之间加校验（如 T10 PI 的 CRC + tag），防止数据在
传输/缓存/错位写入时静默损坏；它不替代 NAND ECC。

**展开**：
- PI 通常 8 B：CRC16 + application tag + reference tag。
- 可检测 misdirected write、lost write、torn write。
- 需要 host/HBA/控制器共同支持；格式要与块大小对齐。
- NAND ECC 保护介质，E2E 保护路径。

**追问**：PI 的 reference tag 怎么用？为什么 E2E 不能替代 ECC？

**追问要点**：PI reference tag 标识逻辑块/版本，检测错位写；E2E 保护路径，不能纠 NAND 位错，所以不能替代 ECC。

#### A26. RBER 和 UBER 是什么？1e-15 从哪来？

**简答**：RBER 是纠错前的原始位错率，UBER 是纠错后仍不可纠的位错率；目标是按产品等级
和规范定的，不是物理常数。常见口径是消费级约 1e-15、企业级约 1e-16 或更低。

**展开**：
- JEDEC JESD218 一类规范把 client/enterprise 的 UBER 目标分开；具体数值以最新规范
  和产品规格为准。
- **不要把 1e-15 说成“企业级目标”**：企业级通常要求更低；1e-15 更接近消费级/通用口径。
- NAND 随 P/E、retention、read disturb 变差，RBER 上升；ECC 强度要保证全生命周期达标。
- 要说“目标值 + 依据”，不要说“NAND 天然 1e-15”。

**追问**：RBER 怎么测？ECC 失败率怎么估？

**追问要点**：RBER 用读回比对/ECC 统计测；ECC 失败率用位数分布/纠错极限/加速寿命试验估。

#### A27. 什么是 read retry？

**简答**：ECC 失败后，主控调整 NAND 读参考电压/重读（read retry），再尝试解码；
仍失败则软判决/RAID/搬移。

**展开**：
- NAND 的阈值电压会漂移；固定读电压可能落在错误位置。
- 厂商提供 read retry 表/寄存器；主控按序尝试。
- LDPC 软判决需要多次读不同电压。
- 记录 ECC 位数/重试次数，供 PFA 和读 scrub。

**追问**：read retry 和 ECC 的关系？什么时候应该标坏/搬移？

**追问要点**：read retry 是在 ECC 失败后调阈值重读；确认介质坏/重试预算耗尽/坏块扩散时标坏/搬移。

#### A28. 坏块怎么管理？

**简答**：出厂坏块在 OOB/spare 标记，运行期坏块由编程/擦除/读失败产生；主控用 BBT 记录、
Spare 块替换、避免回到 Free Pool。

**展开**：
- 出厂扫描：先读后擦，识别厂商坏块标记。
- 运行期：操作失败 + 重试仍失败 → 标坏、隔离、搬移有效数据。
- BBT 要持久化并多副本；掉电不能丢。
- 预留 Spare/OP 保证容量不因坏块无声流失。

**追问**：坏块表怎么保证掉电一致？坏块替换和 OP 的关系？

**追问要点**：BBT 多副本+版本/校验+掉电一致；坏块替换消耗 Spare/OP，不能把坏块回 Free。

#### A29. 什么是 interleaving / 多通道并行？

**简答**：多通道、多 CE、多 LUN、多 plane 提供并行；聚合带宽受总线、die busy、
ECC/DMA/CPU、功耗和调度限制。

**展开**：
- channel 级并行需要不同通道；同通道多 CE 共享总线。
- LUN 可独立执行命令；plane 可并行编程/读。
- 调度要避免把请求集中到一个 die。
- 理论带宽 = 并行度 × 页大小 / 操作时间；实际受瓶颈限制。

**追问**：为什么增加通道不一定线性提升？plane 并行的约束是什么？

**追问要点**：通道增加受总线/die busy/ECC/CPU/功耗限制；plane 并行受同 die 命令/状态/时序约束。

#### A30. 主控固件的启动流程一般是什么？

**简答**：上电 ROM → bootloader → 固件校验/加载 → 时钟/内存/外设初始化 → NAND 探测/ONFI →
BBT/介质扫描 → checkpoint/journal 恢复 → ready。

**展开**：
- 早期用保守时序，确认器件后再切高速。
- 介质版本不匹配可能格式化；掉电恢复要重放 journal。
- 固件更新要有双镜像/回滚。
- 启动时间也是产品指标。

**追问**：启动过程中掉电怎么办？如何保证固件不被刷坏？

**追问要点**：启动掉电要靠双镜像/回滚/原子更新；固件更新要校验、备份、失败回滚，不能刷一半。

### 卷 B：定量与设计

#### B1. 1 TB、4 KiB IU、4 B/entry 的 L2P 表有多大？放哪？

**简答**：1 TB / 4 KiB = 2^28 条，4 B/条 = 1 GiB。

**推导**：
- 1 TB = 2^40 B；4 KiB = 2^12 B；条数 = 2^28；×4 B = 2^30 B = 1 GiB。
- 若 IU = 512 B，条数 ×8，表变成 8 GiB；所以大容量 DRAM-less 必须用更大 IU 或 cache。
- 实际还要算 OP/元数据；按物理映射空间算会比 1 GiB 更大。

**落点**：有 DRAM 就放 DRAM；DRAM-less 放 NAND 全表 + SRAM region cache，必要时用 HMB。

**追问**：4 KiB IU 对 WAF 有什么影响？为什么不能无限增大 IU？

**追问要点**：4 KiB IU 降低表大小但 WAF 可能升高（部分页更新变整 IU）；不能无限增大，否则写放大/读放大变差。

#### B2. 给定 tR/tPROG 和并行度，怎么估读写带宽？

**简答**：理论上限 ≈ 并行度 × 页大小 / 操作时间；实际取总线、ECC、调度、功耗的最短板。

**推导**：
- 读：`N_ch × N_plane × page / tR`；写：`N_ch × N_plane × page / tPROG`。
- 例：8 通道 × 4 plane × 16 KiB / 50 μs ≈ 10.5 GB/s（读）；写 600 μs ≈ 0.87 GB/s。
- **这是【本仓/旧器件】口径**：单通道 ONFI 400 MT/s × 8 bit ≈ 400 MB/s；8 通道 ≈ 3.2 GB/s。
- 当前主流同步接口（NV-DDR/NV-LPDDR）到 1.2~2.4 GT/s 量级，总线更宽；
  实际仍要减 ECC/CRC/元数据开销，并考虑 die busy、调度空转。

**追问**：为什么随机写比顺序写慢？QD 提高后瓶颈会转移到哪？

**追问要点**：随机写要 GC/元数据/非对齐，顺序写可满页；QD 提高后瓶颈转到 NAND/ECC/CPU/主机接口。

#### B3. WAF 怎么定义？GC 如何推高 WAF？

**简答**：WAF = NAND 实际写入 / 主机写入；GC 搬移有效页是主要来源。

**推导**：
- 设 victim 有效页比例 u；回收 1 页空间要搬 `u/(1-u)` 页。
- 稳态 WAF ≈ `1/(1-u)`；u 越高 WAF 越差。
- 均匀随机 + greedy GC 下 `u ≈ 1/(1+OP)`（OP 按相对用户容量计），所以 `WAF ≈ 1 + 1/OP`。
- OP=10% 时理论上限约 11；实际因热冷分离、SLC cache、victim 选择低于上限，不能把 11 当实测值。

**追问**：为什么实际 WAF 常低于公式？你会怎么测 WAF？

**追问要点**：公式假设均匀随机/greedy；实际有热冷/SLC cache/更好 victim 选择；用 NAND 写入计数/主机写入计数测。

#### B4. OP 与稳态 WAF、寿命、性能是什么关系？

**简答**：OP = 物理容量 − 用户容量；OP 越大，GC 越容易找到低有效页 victim，WAF 和尾延迟
越低，但可用容量越小。

**展开**：
- 企业级常用更高 OP 换稳态性能和寿命。
- 消费级用 SLC cache/动态 OP 平衡。
- OP 不是越大越好：成本、容量、GC 触发频率都要算。
- 10% 是本仓选择，不是行业唯一值。

**追问**：动态 OP 怎么实现？OP 和 endurance 的关系怎么估？

**追问要点**：动态 OP 按工作负载/寿命调整预留；OP 越大 WAF 越低、endurance 越高，但容量越小。

#### B5. 用 Little's law 解释 QD、IOPS、延迟。

**简答**：平均在途请求 `L = 吞吐 λ × 平均延迟 W`；即 `QD ≈ IOPS × 延迟`。

**推导**：
- 100k IOPS × 100 μs = 10 个在途请求。
- QD 增加可提高吞吐，但延迟也上升；到瓶颈后吞吐饱和。
- 随机写还要叠加 GC 的额外延迟。

**追问**：为什么 QD 从 1 加到 32，IOPS 不线性？BOT QD=1 意味着什么？

**追问要点**：QD 超过并行资源后排队，IOPS 饱和；BOT QD=1，主机命令串行，无法靠 QD 提升。

#### B6. L2P cache 命中率和工作集怎么估？

**简答**：命中率取决于访问局部性；SRAM 需求 = cache 行数 × 每行映射数据 + 状态开销。

**推导**：
- 本仓 64 region × 2 KiB = 128 KiB，覆盖 64 × 512 LBA = 16 MiB 逻辑空间。
- 命中率高则 miss 少；miss 要读 NAND，增加延迟和元数据流量。
- 提高命中：更大 cache、预取、热冷分离、顺序检测。
- 代价：SRAM 占用、查找延迟、回写复杂度。

**追问**：CLOCK 为什么比 LRU 适合？脏行什么时候回写？

**追问要点**：CLOCK 用引用位/second-chance，开销小、近似 LRU；脏行在 eviction/后台 flush/checkpoint 时回写。

#### B7. GC 成本怎么算？

**简答**：GC 成本 = 搬移有效页的读 + 写 + 擦除；有效比例 u 越高，回收越贵。

**推导**：
- 回收 1 页空间搬 `u/(1-u)` 页；再加擦除和映射更新。
- 选择 victim 要看收益/成本，不只看有效页数。
- GC 还占用通道/ECC/CPU，和前台竞争。

**追问**：greedy 和 cost-benefit 的区别？什么时候触发 GC？

**追问要点**：greedy 只看有效页少，cost-benefit 看收益/成本/年龄；GC 在 Free 低水位/紧急/后台触发。

#### B8. 掉电恢复时间怎么估？Journal 大小怎么定？

**简答**：恢复时间 ≈ checkpoint 加载 + journal 回放 + 可能的扫描；journal 大小由
checkpoint 间隔内的元数据写入量决定。

**推导**：
- journal 条目速率 ≈ 主机写速率 × 每写元数据条目数。
- journal 容量 = 速率 × 最长 checkpoint 间隔 × 安全系数。
- 太大恢复慢，太小频繁 checkpoint；要折中。
- 恢复过程再掉电要幂等。

**追问**：checkpoint 期间掉电怎么办？journal 满了怎么办？

**追问要点**：checkpoint 期间掉电用旧 checkpoint+journal 恢复；journal 满了要强制 checkpoint/阻塞或限流。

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

**追问要点**：BCH t 越大 parity/延迟越高，且受码长/实现限制；LDPC 码率按 RBER/延迟/功耗选。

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

**追问要点**：256 MiB DRAM 放不下 1 GiB 表，需更大 IU/压缩/分层/cache；PLP 电容按 flush 时间+余量选。

#### B11. 设计题：DRAM-less 256 GB eMMC，怎么隐藏 L2P miss 延迟？

**简答**：4 KiB IU 表 256 MiB，SRAM 放不下；用 NAND 全表 + SRAM region cache，
靠预取/写缓冲/顺序检测隐藏 miss。

**要点**：
- 增大 IU 可缩小表，但 WAF 上升；要算总成本。
- HMB 可借主机 DRAM 放 cache。
- 写路径尽量顺序、批量，减少随机 miss。
- 元数据日志/检查点保证掉电恢复。

**追问**：miss 延迟怎么估？什么时候该用 HMB？

**追问要点**：miss 延迟 ≈ NAND 读+ECC+调度；工作集大/随机且 SRAM 小、主机支持 HMB 时用 HMB。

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

**追问要点**：证明不丢已回执数据：按 VWC/FUA 语义构造掉电点，校验已确认数据；随机掉电循环+日志+数据比对。

#### B13. 设计题：加 SLC cache，写路径/迁移/一致性怎么设计？

**简答**：SLC 块做写缓存，快写；后台折叠到 TLC，回收 SLC 块；要保证映射和掉电一致性。

**要点**：
- 写路径：host → SLC block → 映射；fold → TLC → 更新映射 → 回收 SLC。
- 缓存满/空闲/温度触发 fold；fold 与前台竞争。
- 掉电：SLC 中数据也要 journal/映射；恢复后继续 fold 或丢弃未确认数据。
- 代价：容量、WAF、磨损；企业级可能不用。

**追问**：SLC cache 写满后性能为什么断崖？怎么避免？

**追问要点**：SLC cache 满后要 fold/直写 TLC/GC，速度断崖；用更大 cache/更好 fold 调度/主机写入限流缓解。

#### B14. 设计题：支持 ZNS，FTL 哪些模块要改？

**简答**：ZNS 把 LBA 空间分成 zone，主机顺序写，设备按 write pointer 追加；设备不做 GC，
WAF 接近 1。

**要点**：
- FTL 只需 zone → PBA 顺序映射；无需复杂 L2P cache/GC。
- 需要 zone 管理命令：open/close/finish/reset、zone report。
- 主机负责数据放置和回收；设备保证顺序/隔离。
- 代价：主机软件改造成本，随机写不适用。

**追问**：ZNS 怎么处理 zone 容量小于 zone 大小？掉电后 write pointer 怎么恢复？

**追问要点**：zone 容量<zone 大小留不可写尾部；write pointer 要持久化/恢复，掉电后从 checkpoint/journal 重建。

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

**追问要点**：看 GC 次数/搬移量/WAF/前台等待/通道利用率；对比关闭 GC/提高 OP/改 workload 的吞吐。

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

**追问要点**：平均值正常 P99 高说明低频高代价事件（GC/miss/retry/HOL）；用分段计时/直方图定位并限流。

#### B17. 设计题：多通道调度器怎么保证公平与读优先？

**简答**：每通道/每 die 独立队列 + 读优先 + 老化/配额 + 背压；目标是避免 HOL blocking
和把读饿死。

**要点**：
- 读优先、写批量、后台配额；must-run 只放防死锁动作。
- 按 die 并行，不把请求集中到一个通道。
- 用 credit/token 限速，避免后台把前台拖垮。
- 监控通道利用率、队列深度、尾延迟。

**追问**：公平和 QoS 冲突时怎么取舍？怎么证明读没有被饿死？

**追问要点**：公平和 QoS 冲突时按业务优先级/权重/截止时间；证明读不被饿死用持续写+GC 下的读 P99/进度。

#### B18. 设计题：坏块管理如何避免容量无声流失？

**简答**：唯一账本 + 唯一闸门：坏块不得留在 Free Pool；Spare 按 plane 补充；
BBT 持久化且掉电一致。

**要点**：
- 出厂扫描、运行期隔离、Block Sparing。
- 池计数用访问器，不手工维护多份。
- 坏块/退役块有明确状态迁移。
- 定期校验账本；容量损失要可解释。

**追问**：坏块表和 OP/Spare 的关系？怎么构造“漏账”负例？

**追问要点**：坏块表记录坏块，OP/Spare 提供替换余量；构造“坏块未从 Free 移除”的负例查漏账。

#### B19. 设计题：FTL 元数据掉电一致性怎么配 journal + checkpoint？

**简答**：journal 记录增量、checkpoint 做全量快照；先写日志再改内存，checkpoint 截断
前日志不能擦。

**要点**：
- WAL 顺序：program-before-map；写成功后再入账。
- checkpoint epoch/版本防止旧日志覆盖新状态。
- 双副本/镜像；恢复时先定位最新 checkpoint，再回放。
- 任何阶段掉电都要幂等，恢复可重入。

**追问**：checkpoint 写一半掉电怎么办？journal 和 L2P 回写谁先？

**追问要点**：checkpoint 写一半用旧版本+journal；journal 先于 L2P 回写/checkpoint 截断，保证可恢复。

#### B20. 设计题：NAND 换成 TLC，读恢复/PFA 要怎么改？

**简答**：更强 ECC（LDPC/软判决）、更多 read retry 档位、更积极的 read scrub/PFA，
并把温度/retention 纳入阈值。

**要点**：
- TLC RBER 更高，BCH t=4 不够。
- read retry 表更复杂，可能需要软读多次。
- PFA 看 ECC 位数趋势、重试次数、读次数。
- GC/WL 要避免把冷数据反复搬移；SLC cache 可能必要。

**追问**：PFA 阈值怎么定？怎么证明读恢复真的生效？

**追问要点**：PFA 阈值按 ECC 位数/重试/读计数趋势和误报/漏报权衡；用注入退化/加速寿命验证读恢复生效。

### 卷 C：项目与调试

> 本卷答案按“项目复盘可讲”的口径写；涉及实测数字的地方标了「按最新实测更新」。
> 你的项目状态以 `docs/design/known_open_items.md` 和最近一次上板记录为准，未上板就说未上板。
> **本卷是项目证据，不是行业标准**：回答时必须区分“本仓选择”与“主流做法”，并说明差异和代价。

#### C1. 用 2 分钟概述你的项目。

**简答**：一句话：在 STM32H743 + MT29F4G08 上做一个分层软件 SSD，重点是把 HIL / FTL / FC
的边界、队列与完成、掉电恢复讲清楚。

**项目概述模板**：
- **背景**：平台无外置 DRAM、无硬件 ECC/FC；目标不是做产品，而是学习主控设计。
- **目标**：把裸 NAND 变成可被 USB MSC 访问的块设备，并验证功能、掉电与性能。
- **做法**：
  - HIL：USB MSC BOT/SCSI 映射、请求拆分、组完成、VWC/deferred error、超时与会话代次。
  - FTL：DRAM-less，L2P 全表 4 MiB 在 NAND，SRAM 只放 64 region × 2 KiB cache；
    wbuf、program-before-map、journal + checkpoint、GC/WL/BBT、读恢复。
  - FC：软件 FC，命令/描述符链/队列、软件 BCH t=4、CRC-32、加扰、MDMA/PIO。
- **结果**：UT 318/318、H2testw、CDM、掉电循环；具体数字按最新实测填
  （例如 H2testw 约 900~1000 MB/s、CDM Q1T1 约 1.0 GB/s、RND4K 约 0.8 GB/s，
  以最近一次记录为准）。
- **局限**：RAID 未实现、BOT QD=1、软件 ECC 受 CPU 限制、无 DRAM、多 LUN 未充分验证。

**追问**：这个项目最像真实主控的地方是什么？最不像的地方是什么？

**追问要点**：最像：分层/队列/完成/ECC/掉电恢复/FTL 机制；最不像：软件 FC、单通道、BOT、无 DRAM、单 FTL。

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

**追问要点**：先换主机接口/HIL（NVMe/UAS）或 FC 硬件化；看目标是性能还是学习分层。

#### C3. 一条写请求从 SCSI 到 NAND 再回来，经过哪些层？

**简答**：SCSI WRITE(10) → HIL 解析/组提交 → FTL wbuf 攒页/分配 → FC 描述符链 →
NAND 编程 → 完成回调 → L2P/Journal/BST → HIL 完成/CSW。

**展开**：
- HIL：请求对象、槽、组、完成标志；非 FUA 可早回执。
- FTL：wbuf、allocator、program-before-map、L2P dirty、journal。
- FC：命令/描述符/队列、ECC/CRC/加扰、UOP/FMC、状态/ECC 回写。
- 完成：FTL 结算，HIL 发 CSW；错误走 deferred error/sense。

**追问**：哪个阶段掉电会丢数据？哪个阶段可以早回执？

**追问要点**：掉电丢数据：早回执未落盘、编程成功映射未入账、checkpoint/journal 未持久化；可早回执：非 FUA VWC 写。

#### C4. 掉电恢复怎么设计？哪个时刻掉电会丢数据？

**简答**：核心是“先编程后映射 + journal + checkpoint + 顺序屏障”；掉电后重放 journal、
加载 checkpoint、必要时扫描。

**展开**：
- 已回执但未落盘的写：VWC 下可能丢，靠 FLUSH/FUA 收口。
- 编程成功但映射未入账：journal 保证恢复。
- checkpoint 截断 journal 要有顺序；恢复要幂等。
- 证明：随机掉电循环 + 数据校验 + 恢复日志。

**追问**：哪个时刻最危险？怎么证明“不丢已回执数据”？

**追问要点**：最危险是数据页已编程/映射未入账、L2P 已改/journal 未持久化；用掉电循环+数据校验+恢复日志证明。

#### C5. 项目里最难的一个缺陷是什么？

**简答**：示例：FTL speed 测试中 ring 满 + drain stall 误判导致吞吐崩塌/卡住；
根因是把“暂时满”当成“永久 stall”。

**复盘示例**：
- **背景**：长时间随机写后吞吐骤降或卡住。
- **目标**：定位是 NAND、FC 还是 FTL 调度。
- **做法**：加 ring 占用/drain 状态计数器，复现；检查 credit/唤醒路径；修正判据。
- **结果**：UT + 板端 speed 复跑恢复；补负例防回归。
- **教训**：“状态判据要有区分力”，不能只看一个布尔量。

**提醒**：换成你自己的案例；必须能说清现象、根因、证据、修复、回归。

**追问**：怎么证明修好了？怎么防止回归？

**追问要点**：证明修好：复现负例→修复→同负例通过+UT/板端回归；防回归：加断言/负例/计数器。

#### C6. HardFault 怎么定位？

**简答**：先保现场：栈帧、EXC_RETURN、CFSR/HFSR/MMFAR/BFAR、PC/LR；再判断是总线/
内存/用法/硬件异常。

**展开**：
- Cortex-M7 异常帧；`fault_port.c` 保存现场。
- 常见：空指针、越界、栈溢出、未对齐、DMA 踩内存、cache 不一致。
- 用 map/反汇编定位 PC；检查调用栈和变量。
- 复现负例 + 断言/守卫；release 也要有运行期拒绝。

**追问**：HardFault 和 MemManage/BusFault 怎么区分？怎么抓调用栈？

**追问要点**：HardFault 是异常总入口，MemManage/BusFault 是具体 fault 类型；抓栈帧/CFSR/HFSR/MMFAR/BFAR/PC/LR。

#### C7. 断言失败/静默失效怎么排查？

**简答**：静默失效是“跑通但功能没生效”；要靠负例、计数器、注入和“功能确实改变输出”的
证据，不能靠零告警。

**展开**：
- 例：CRC 恒通过、状态字节丢弃、`plane_paa[]` 未填、断言恒真。
- 方法：构造必然失败的负例；检查中间状态；对比开关前后输出。
- 断言只在 debug；release 要有运行期拒绝。
- 记录证据：日志、计数器、板端结果。

**追问**：举一个你项目里的静默失效风险？怎么构造负例？

**追问要点**：例：CRC 恒过/状态字节丢弃/plane 数组未填；负例注入错误让路径必失败，检查是否真报错。

#### C8. D-Cache 与 DMA 一致性怎么处理？

**简答**：CPU 写内存后启动 DMA 要 clean；DMA 写内存后 CPU 读要 invalidate；
缓冲区按 cache line 对齐，或用 non-cacheable 内存。

**展开**：
- 本仓 FC 页缓冲在 `AXI_NOCACHE`；2D 拷贝源若可缓存，按 32 B 边界 clean。
- 否则 CPU 看到旧数据/DMA 读到旧数据。
- 还要内存屏障保证顺序。
- 调试时 SWD 读可缓存内存也可能看到旧值。

**追问**：clean 和 invalidate 的区别？为什么按 cache line 对齐？

**追问要点**：clean 把 cache 写回内存，invalidate 丢弃 cache 让 CPU 重读；按 cache line 对齐避免部分行/邻居污染。

#### C9. 怎么测性能？H2testw、CDM、UT 分别证明什么？

**简答**：UT 证功能/回归；H2testw 证顺序吞吐 + 数据完整性；CDM 证随机/顺序/QD 性能；
掉电/压力证可靠性。

**展开**：
- H2testw：写满 + 读回校验，适合 U 盘。
- CDM：QD1/QD32、顺序/随机；BOT 下 QD>1 无意义。
- UT：分层功能，不证性能。
- 每项给口径和版本，避免“跑分即结论”。

**追问**：为什么 BOT 下 Q32T1 是 0？怎么测真实随机 IOPS？

**追问要点**：BOT QD=1，Q32 不产生并发；测真实随机 IOPS 用 UAS/NVMe 或设备内部并行口径。

#### C10. 怎么测掉电？

**简答**：在写/GC/CP 的随机时刻断电，重启后校验数据、恢复时间、日志和映射一致性；
重复多轮。

**展开**：
- 受控继电器/电源开关；记录断电时刻。
- 校验已回执数据（按 VWC 语义）和文件系统一致性。
- 检查 journal/CP 恢复路径、坏块、重复上电。
- 失败要能复现并定位到阶段。

**追问**：怎么区分“允许丢的最后数据”和“不该丢的数据”？

**追问要点**：按协议语义：FUA/FLUSH 成功后的数据不该丢；VWC 未 FLUSH 的最后数据允许丢，其余不该丢。

#### C11. 怎么测读干扰、保持性、坏块？

**简答**：读循环测读干扰，高温/长时间测保持性，P/E 循环测磨损，注入/实际坏块测 BBT
和读恢复。

**展开**：
- 读干扰：对同一块反复读，观察 ECC 位数/失败。
- retention：写后高温烘烤再读。
- 坏块：标记/替换/搬移/容量账本。
- 需要判据和阈值，不只看“能读”。

**追问**：ECC 位数上升多少该搬移？PFA 阈值怎么定？

**追问要点**：阈值按 ECC 位数/重试趋势和 PFA 误报/漏报定；用加速退化/注入验证搬移阈值。

#### C12. UT 怎么设计负例？怎么避免“判据没有区分力”？

**简答**：负例要能让错误路径真的执行，并验证“该失败时失败、不静默成功”；
用注入/桩/边界值。

**展开**：
- 注入 NAND 错误、超时、掉电、池满、非法参数。
- 检查返回码、状态、资源回收、无双重完成。
- 覆盖 M/N/K：红过/缝已确认/不可构造。
- 每个断言要有负例（C7）。

**追问**：怎么证明负例不是恒真？怎么测 release 路径？

**追问要点**：负例要能失败；release 路径用运行期拒绝/注入测，不能只靠 debug 断言。

#### C13. 提交/完成怎么配对？超时、拔出、复位怎么回收？

**简答**：用请求 id/tag 和组完成表配对；超时/拔出/复位按会话代次回收，避免重复完成
或资源泄漏。

**展开**：
- 提交与完成解耦；完成只认 tag。
- 超时要尽力中止，不能假设 NAND 立即停。
- 会话代次区分新旧主机会话。
- 资源归属：槽、buffer、FC 命令。

**追问**：超时后 NAND 还在跑怎么办？怎么防 double completion？

**追问要点**：超时后标记 stale/按会话代次丢弃迟到完成；完成只认 tag/槽，防 double completion。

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

**追问要点**：受通道/die/总线/ECC/CPU 限制；用每 die 队列/等待时间/利用率发现 HOL。

#### C15. 你的项目有哪些未验证/已知限制？怎么诚实表达？

**简答**：诚实分层：已设计、已构建、已上板验证；RAID 未实现、BOT 单命令、
软件 ECC 慢、无 DRAM、多 LUN 范围有限。

**展开**：
- 用台账 `docs/design/known_open_items.md` 说明风险和缺口。
- 更重要的是知道边界和验证方法。
- 不要把“UT 通过”说成“产品验证”。

**追问**：哪个限制最影响性能？你下一步怎么解？

**追问要点**：短期 BOT/软件 ECC/单线程 CPU；长期硬件 FC/多通道/DRAM；按工作负载定位。

#### C16. 如果给你更多时间，你先做什么？

**简答**：先收口已知风险/未验证项，再做性能（ECC/调度）和接口（NVMe/UAS），
最后扩展容量/TLC/多 LUN。

**展开**：
- 按影响 × 风险排序。
- 每项给验证判据。
- 不堆功能，先保证正确性和可观测性。

**追问**：为什么先做可观测性？

**追问要点**：没有可观测性就无法定位瓶颈/证明修复；先加计数器/日志/分段计时，再做优化。

#### C17. 这个项目最值得复盘的三个设计决策是什么？

**简答**：DRAM-less 的 L2P 布局、单 FTL + 全局坐标、VWC/完成语义与掉电恢复顺序；每个都有明确的代价。

**展开**：
- DRAM-less：表在 NAND + region cache，换低 WAF/低成本，代价是 miss/回写/恢复复杂度。
- 单 FTL：全局 LBA 简单，代价是少了多实例并行/隔离的练习。
- VWC + journal/checkpoint：性能与掉电一致性之间的取舍。

**追问**：哪个决策的代价最大？

**追问要点**：DRAM-less 的 miss/回写/恢复链路最长；软件 FC 的 CPU 开销也大。两者叠加决定了本仓的性能上限。

#### C18. 如果重新设计一次，你会先改哪一层？为什么？

**简答**：看目标：要性能先改 HIL/FC（NVMe/UAS、硬件 FC）；要理解深度先补多 LUN/多实例 FTL。

**展开**：
- 性能：BOT/软件 ECC/单线程是当前瓶颈。
- 可靠性：PLP、SLC cache、TLC/LDPC。
- 可扩展：多通道/多 LUN/多实例。

**追问**：为什么不是先换 NAND？

**追问要点**：换 NAND 会改变 ECC/FTL 参数，但接口和分层还是一样的；先定位瓶颈，再决定换器件还是换架构。

#### C19. 项目里哪个结论曾经是错的？后来怎么证伪的？

**简答**：例：曾把“跑通/零告警”当验证，后来发现状态字节/CRC 没生效；用负例和证据证伪。

**展开**：
- 现象、根因、修复、回归。
- 判据要有区分力；验证状态要如实标注。
- 现在用负例、计数器、板端证据。

**追问**：怎么避免同类错误？

**追问要点**：每个断言配负例；每个功能给“确实改变输出”的证据；release 路径也要有运行期拒绝。

#### C20. 下一步最想补哪块主控能力？为什么？

**简答**：多通道/多 LUN 调度、硬件 FC 接口、TLC/LDPC；分别对应性能、分层和可靠性短板。

**展开**：
- 性能：硬件 FC/多通道/DRAM。
- 可靠性：TLC/LDPC/PLP/PFA。
- 接口：NVMe/UAS、多队列。

**追问**：为什么先补这个而不是别的？

**追问要点**：按“当前瓶颈 × 可验证性 × 学习目标”排序；先补能形成完整闭环、又能上板验证的能力。

## 第三部分：追问链

> 每条链 3~5 层，每层按「简答 / 展开 / 追问」组织；下一层就是上一层的追问；最后一层用「收束」收尾。
> 链用于连续推导，不替代第一部分的广度题单。

### 链 1：主控隐藏了什么 → 可靠性

#### 第 1 层 · 主控对主机隐藏了哪三件事？

**简答**：地址翻译、可靠性、并行与调度。

**展开**：
- 地址翻译：LBA→PBA/PAA、擦除/坏块/GC。
- 可靠性：ECC/CRC/retry/RAID，把 RBER 压到 UBER 目标。
- 并行与调度：多通道/多 plane/队列，把带宽和延迟做到可接受。

**追问**：如果只缺可靠性、不缺地址翻译，主机看到的是“读失败”还是“读错数据”？

---

#### 第 2 层 · 只缺可靠性时，主机看到读失败还是读错数据？

**简答**：两种都可能。ECC 不可纠 → 读失败；ECC 误纠且没有 CRC/PI 兜底 → 静默读错。

**展开**：
- 读失败：ECC 报告不可纠，上层能检测。
- 静默读错：ECC 译到错误码字，但 CRC/PI 没覆盖或没启用。
- 关键不是“有没有 ECC”，而是“有没有检测层 + 端到端校验”。

**追问**：ECC、CRC、RAID 各防什么？

---

#### 第 3 层 · ECC、CRC、RAID 各防什么？

**简答**：ECC 纠随机位错；CRC 检测数据通路/误纠；RAID 恢复整 die/CW 丢失。

**展开**：
- ECC：位级纠错，覆盖 META+CRC+USER。
- CRC：检测错误，不纠错；抓 ECC 误纠和数据通路错。
- RAID：成员级恢复，需要条带/parity。
- 副本：适合元数据/小对象。

**追问**：为什么 ECC 会“误纠”？怎么发现？

---

#### 第 4 层 · 为什么 ECC 会误纠？怎么发现？

**简答**：超过纠错能力或译码落到错误码字时可能误纠；用 CRC/PI 兜底，并用注入负例验证。

**展开**：
- BCH 超过 t 或译码错误，可能“纠正”到另一个合法码字。
- CRC 覆盖用户数据，能抓大部分误纠。
- 端到端 PI/E2E 防路径错位。
- 负例：注入位错，确认 CRC/PI 真的报错。

**收束**：可靠性不是“上一个 ECC”，而是分层检测/纠正链；每层都要有区分力。

### 链 2：DRAM-less → L2P → 掉电

#### 第 1 层 · 本仓为什么 DRAM-less？

**简答**：平台没有 DRAM、SRAM 装不下 4 MiB L2P 表；同时是主动设计（NAND 全表 + region cache + journal）。

**展开**：
- 用户容量 424 MiB，L2P 全表 4 MiB。
- SRAM 只放 64 region × 2 KiB = 128 KiB cache。
- 表在 NAND，miss 时按需加载。
- 同时用 journal/checkpoint 保掉电一致性。

**追问**：L2P 表到底多大？怎么算？

---

#### 第 2 层 · L2P 表多大？怎么算？

**简答**：1 TB / 4 KiB × 4 B = 1 GiB；本仓 424 MiB 用户 / 512 B IU，全表 4 MiB。

**展开**：
- 条数 = 容量 / IU；每条 4 B。
- IU 越大表越小，但 WAF 可能升高。
- 本仓按物理映射空间 1,048,576 IU × 4 B = 4 MiB。
- 表大小决定能不能放 SRAM/DRAM。

**追问**：L2P miss 延迟怎么隐藏？

---

#### 第 3 层 · L2P miss 延迟怎么隐藏？

**简答**：region cache、预取、写缓冲、顺序检测；HMB 是可选项。

**展开**：
- cache 命中直接读 entry；miss 读 NAND region。
- 预取/顺序检测减少随机 miss。
- 写缓冲合并小写，减少映射更新。
- HMB 借主机 DRAM 扩大 cache。

**追问**：脏行回写时掉电怎么办？

---

#### 第 4 层 · 脏行回写时掉电怎么办？

**简答**：journal + checkpoint + program-before-map；回写/恢复都要幂等。

**展开**：
- 回写前记 journal，回写成功后 commit。
- 目录/live 位图原子更新。
- 恢复时重放/截断，不能把半更新当有效。
- 掉电测试要覆盖“回写中/commit 中”。

**追问**：如果给你外置 DRAM，先改哪一层？

---

#### 第 5 层 · 给外置 DRAM 先改哪一层？

**简答**：FTL 最先受益；HIL/FC 接口基本不变。

**展开**：
- L2P 全表可进 DRAM，region cache 简化。
- miss/回写路径变短，尾延迟下降。
- HIL 的 VWC/超时语义可保持不变。
- FC 仍按原描述符链执行。

**收束**：DRAM-less 的代价集中在 FTL 的 miss/回写/恢复，不在 FC 时序。

### 链 3：一条写命令 → NAND → 掉电恢复

#### 第 1 层 · 一条 WRITE(10) 从主机到 NAND 经过哪些层？

**简答**：HIL 解析/组提交 → FTL wbuf/分配 → FC 构链 → NAND program → 完成回调 → L2P/journal → HIL CSW。

**展开**：
- HIL：请求对象、组、槽、完成标志；非 FUA 可早回执。
- FTL：wbuf、allocator、program-before-map、L2P dirty、journal。
- FC：命令/描述符/队列、ECC/CRC/加扰、UOP/FMC、状态/ECC 回写。
- 完成：FTL 结算 → HIL 发 CSW；错误走 deferred error/sense。

**追问**：哪些阶段可以早回执？哪些必须等介质？

---

#### 第 2 层 · 哪些阶段可以早回执？哪些必须等介质？

**简答**：VWC 下非 FUA 写可提交后早回执；FUA/FLUSH 必须等 FTL/介质完成。

**展开**：
- 早回执：主机可以继续发下一条，失败走 deferred error。
- FUA：本条命令必须等真正落介质才回 CSW。
- FLUSH：建立持久性屏障，覆盖之前的 VWC 数据。
- 掉电风险：早回执但未落盘的数据可能丢；要靠 FLUSH/fsync 收口。

**追问**：为什么必须“先编程后映射”？

---

#### 第 3 层 · 为什么必须先编程后映射？

**简答**：先写数据页，成功后才更新 L2P/journal；反了会把 LBA 映射到未写或写失败的页。

**展开**：
- 数据页写成功 → 更新 L2P + journal；失败则 L2P 不动，旧映射仍有效。
- 反序：L2P 先指向新页，但 NAND 编程失败/掉电 → 读回垃圾或旧数据。
- 恢复：journal 重放 + program-before-map 保证“映射只指向已成功写入的页”。

**追问**：掉电在哪个窗口最危险？怎么证明不丢已回执数据？

---

#### 第 4 层 · 掉电在哪个窗口最危险？怎么证明不丢已回执数据？

**简答**：最危险是“数据页已编程、映射未入账”和“L2P 已改、journal/checkpoint 未持久化”；用随机掉电循环 + 数据校验 + 恢复日志证明。

**展开**：
- 窗口 A：NAND program 成功，L2P/journal 未更新 → 恢复时靠 journal 重放。
- 窗口 B：L2P 改了，journal/checkpoint 未落盘 → 靠 WAL/顺序和幂等恢复。
- 证明：按 VWC 语义区分“允许丢的最后数据”和“不该丢的数据”；重复多轮。
- 反例：注入掉电/失败，检查映射是否指向失败页。

**收束**：写路径正确性 = 完成语义（VWC/FUA）+ 入账顺序（program-before-map）+ 恢复证据（journal/checkpoint + 掉电测试）。

### 链 4：一条读命令 → 读失败 → 读恢复/PFA

#### 第 1 层 · 一条读命令从主机到 NAND 经过哪些层？

**简答**：HIL 解析/拆分 → FTL L2P 查找 → FC 描述符链 → NAND 读 → ECC/CRC → 数据回主机。

**展开**：
- HIL：请求对象、组、槽；READ 按 chunk 交付。
- FTL：L2P 命中/miss，定位 PBA/PAA。
- FC：读命令、tR、数据传输、ECC/CRC。
- 完成：per-CW 状态/ECC 位数 → FTL/HIL。

**追问**：如果 NAND 读失败，第一层怎么处理？

---

#### 第 2 层 · NAND 读失败第一层怎么处理？

**简答**：先重读/read retry/调整读阈值，再交给 ECC 解码；多数是阈值漂移/读干扰，可恢复。

**展开**：
- 重读同地址，排除瞬时错误。
- read retry 调参考电压。
- ECC 解码，记录 ECC 位数。
- 仍失败才进入更高成本恢复。

**追问**：ECC 也不可纠时怎么办？

---

#### 第 3 层 · ECC 不可纠时怎么办？

**简答**：尝试软判决/RAID/其他副本，仍失败则重读搬移、标坏，把坏块移出 Free。

**展开**：
- 软判决/多次读。
- RAID 用条带成员重建。
- 搬移有效数据到新块。
- 标坏/退役，避免扩散。

**追问**：怎么在不可纠之前就发现介质退化？

---

#### 第 4 层 · 怎么在不可纠之前发现介质退化？

**简答**：PFA 看 ECC 位数/重试次数/读计数趋势；趋势上升就提前 scrub/搬移/退役。

**展开**：
- ECC 位数分布/最大值/趋势。
- read retry 次数、program/erase 失败。
- 读计数/读干扰阈值。
- 温度/保持性预算。

**收束**：读恢复是成本递增的阶梯；PFA 的价值是把“不可纠”提前成“可搬移”。


### 链 5：GC → WAF → OP → WL

#### 第 1 层 · GC 什么时候触发、怎么搬移？

**简答**：Free 低于水位、写路径紧急或后台周期触发；选 victim，迁移有效页，更新 L2P/journal，擦除后归还 Free。

**展开**：
- 触发：水位、紧急 GC、后台配额。
- victim：有效页少、擦除次数、年龄、冷热。
- 迁移：读有效页→写新页→改映射。
- 擦除：整块擦除后回 Free。

**追问**：为什么 GC 会让 WAF 大于 1？

---

#### 第 2 层 · 为什么 GC 会让 WAF 大于 1？

**简答**：WAF = NAND 写入 / 主机写入；GC 搬移有效页、元数据、非对齐写都会增加 NAND 写入。

**展开**：
- GC 搬移是最大来源。
- journal/checkpoint/映射更新也计入。
- 非对齐/小写导致部分页更新。
- WAF 越低，寿命和稳态 QoS 越好。

**追问**：OP 为什么能降低 WAF？

---

#### 第 3 层 · OP 为什么能降低 WAF？

**简答**：OP 让 GC 更容易找到低有效页 victim，减少搬移量，从而降低 WAF、提升 endurance 和稳态性能。

**展开**：
- 更多空闲空间 → victim 有效比例更低。
- WAF 降低 → 同样主机写入消耗更少 P/E。
- 代价：可用容量减少。
- 10% OP 是容量 vs 性能/寿命的取舍。

**追问**：WL 怎么和 OP/GC 配合？

---

#### 第 4 层 · WL 怎么和 OP/GC 配合？

**简答**：动态 WL 在写路径顺带均衡，静态 WL 后台搬冷数据；OP 提供搬移空间，GC 提供回收路径。

**展开**：
- 动态 WL：高擦除块的数据搬到低擦除块。
- 静态 WL：定期搬冷数据，覆盖长期不更新的块。
- 目标是最坏擦除次数可控，不是平均值好看。
- 静态 WL 会增加 WAF，要用低配额。

**收束**：GC 回收空间、OP 降低 WAF、WL 均衡磨损；三者共同决定寿命和稳态性能。

### 链 6：FC 命令 → 描述符 → ECC/CRC/加扰

#### 第 1 层 · FTL 给 FC 的是什么？

**简答**：FTL 给 FC 命令 + 描述符链：访问哪些 CW、数据 buffer、方向、ECC 模式；FC 负责执行。

**展开**：
- 命令对象：ch/ce/lun、PAA、方向、ECC 模式、链头。
- 描述符：逐 CW 的 buffer/CW 位图/状态。
- FTL 不碰 NAND 寄存器/时序。
- FC 不做 L2P/GC。

**追问**：描述符怎么表达“读哪些 CW”？

---

#### 第 2 层 · 描述符怎么表达“读哪些 CW”？

**简答**：用 CW 位图/平面位图 + PAA + 数据 buffer；完成时回写 per-CW 状态和 ECC 位数。

**展开**：
- CW 位图：选择页内哪些 CW。
- PAA：定位 page/block/plane。
- buffer：数据搬到哪。
- 状态：每 CW 成功/失败/ECC 计数。

**追问**：数据路径的顺序是什么？

---

#### 第 3 层 · 数据路径的顺序是什么？

**简答**：写：META→CRC→加扰→ECC→NAND；读：ECC→解扰→CRC→META。

**展开**：
- META 记录 LBA，CRC 覆盖 USER。
- 加扰在 ECC 前，parity 不参与加扰。
- ECC 覆盖 META+CRC+USER。
- 读路径反向，任何一步失败都要报 per-CW 状态。

**追问**：读回时怎么验证数据没坏？

---

#### 第 4 层 · 读回时怎么验证数据没坏？

**简答**：ECC 先纠/检，再解扰，CRC 校验 USER，META 自洽校验；失败则 read retry/RAID/搬移。

**展开**：
- ECC 报可纠/不可纠。
- CRC 抓误纠/数据通路错。
- META 与 PAA 低位自洽校验。
- 失败进入读恢复阶梯。

**收束**：FC 的数据路径是“编码顺序 + 分层校验”；任何一层都不能单独保证正确性。

### 链 7：HIL 请求 → 组完成 → VWC/超时

#### 第 1 层 · 主机命令怎么变成内部请求？

**简答**：HIL 解析 SCSI/NVMe 命令，生成请求对象，按 chunk/LBA 拆成子请求，组提交给 FTL。

**展开**：
- 请求对象：LBA、长度、方向、槽、FUA。
- 拆分：按传输/chunk/LBA 边界。
- 组：聚合子请求完成。
- 背压：接受/忙/错误。

**追问**：一条 READ 怎么拆、怎么聚合完成？

---

#### 第 2 层 · 一条 READ 怎么拆、怎么聚合完成？

**简答**：按 chunk 拆成子请求，每个子请求对应 FTL/FC 操作；组状态记录剩余数量，全部完成才回执。

**展开**：
- pending 槽/op tag 跟踪在飞子操作。
- 子请求完成更新组状态。
- 全部完成 → HIL 发 CSW/完成项。
- 任一失败 → 组失败/错误映射。

**追问**：三级完成链怎么走？

---

#### 第 3 层 · 三级完成链怎么走？

**简答**：FC 命令完成 → FTL 子操作/组完成 → HIL 主机请求完成；每级有自己的状态/回调。

**展开**：
- FC：NAND 命令/描述符完成，写 per-CW 状态。
- FTL：子操作/组结算，更新映射/journal。
- HIL：主机请求完成，发 CSW/完成项。
- 解耦让主循环继续推进其他请求。

**追问**：VWC 早回执和掉电怎么处理？

---

#### 第 4 层 · VWC 早回执和掉电怎么处理？

**简答**：非 FUA 写可早回执，失败走 deferred error；掉电可能丢早回执未落盘数据，靠 FLUSH/fsync 收口。

**展开**：
- 早回执：主机继续发下一条。
- 读覆盖：读必须看到未落盘写。
- FLUSH：持久性屏障。
- 掉电：未 FLUSH 的最后数据可能丢。

**追问**：超时/拔出/复位怎么回收？

---

#### 第 5 层 · 超时/拔出/复位怎么回收？

**简答**：两级超时 + 会话代次；超时/拔出回收槽/buffer/FC 命令，迟到完成按代次丢弃。

**展开**：
- 主机命令超时 + 设备内部操作超时。
- 会话代次在 mount/umount/reset 推进。
- 完成只认 tag/槽 + 代次。
- 防 double completion/资源泄漏。

**收束**：HIL 的正确性 = 请求拆分 + 组完成 + 持久性语义 + 超时/代次回收。

### 链 8：调度 → 读饥饿 → 尾延迟

#### 第 1 层 · 主控为什么需要调度？

**简答**：调度分配共享资源（通道/die/ECC/CPU/缓冲）给前台读写、GC/WL、元数据；没有调度会饿死读、尾延迟爆炸。

**展开**：
- 资源有限：通道、die、ECC、CPU、buffer。
- 竞争方：host 读/写、GC、WL、journal/checkpoint。
- 目标：吞吐、延迟、公平、隔离。

**追问**：仲裁算法有哪些谱系？

---

#### 第 2 层 · 仲裁算法有哪些谱系？

**简答**：FIFO 简单无 QoS；轮询公平；加权按权重；截止时间/EDF 保延迟；本仓是优先级 + 负载档位/token bucket。

**展开**：
- FIFO：简单，容易 HOL。
- RR：公平，不区分延迟。
- WFQ：按权重分带宽。
- EDF：保截止时间。
- 本仓：读优先 + 后台配额。

**追问**：读饥饿为什么重要？

---

#### 第 3 层 · 读饥饿为什么重要？

**简答**：GC/写占满通道/CPU，读等不到资源；本仓读优先派发、每 die host 快路径、后台 credit/must-run 限制。

**展开**：
- 读优先：host 读快路径先走。
- 后台配额：限制 GC/WL 每轮工作量。
- must-run 只放防死锁任务。
- 监控读 P99/等待时间。

**追问**：尾延迟从哪来、怎么压？

---

#### 第 4 层 · 尾延迟从哪来、怎么压？

**简答**：来自 GC/后台干扰、L2P miss、NAND retry/ECC、DMA/队列、HOL；用读优先、后台限流、预取、隔离、准入控制压低。

**展开**：
- GC/后台：配额/must-run 限制。
- L2P miss：cache/预取/顺序检测。
- NAND/ECC：read retry、PFA、避免坏块扩散。
- 队列：避免大请求阻塞小请求。

**收束**：调度不是“让所有请求都公平”，而是“保证关键路径的延迟上界”。


### 链 9：坏块 → BBT → 容量账本

#### 第 1 层 · 坏块从哪来？

**简答**：出厂坏块在 OOB/spare 标记；运行期由 program/erase/read 失败产生；重试无效后标坏。

**展开**：
- 出厂扫描：先读后擦，识别厂商坏块标记。
- 运行期：操作失败 + 重试仍失败 → 标坏。
- 坏块可能扩散/影响邻块。
- 坏块不能回 Free Pool。

**追问**：坏块怎么记录、怎么持久化？

---

#### 第 2 层 · 坏块怎么记录、怎么持久化？

**简答**：用 BBT 记录坏块/状态；多副本 + 版本/校验，掉电后能一致恢复。

**展开**：
- BBT 存坏块位图/表。
- 多副本/版本/CRC 防丢/防旧。
- 恢复时重建或拒绝挂载。
- 坏块状态与 BST/Free Pool 对账。

**追问**：坏块替换怎么介入？

---

#### 第 3 层 · 坏块替换怎么介入？

**简答**：Block Sparing 用 Spare 块替换坏块；Spare 按 plane 预留，不能和性能 OP 混用。

**展开**：
- Spare 是坏块替换余量。
- OP 是性能/寿命预留。
- 替换后更新 BBT/映射/账本。
- 替换不能无限，容量损失要可解释。

**追问**：怎么防“容量无声流失”？

---

#### 第 4 层 · 怎么防“容量无声流失”？

**简答**：唯一账本 + 唯一闸门：坏块/退役块不得留在 Free Pool；池计数用访问器，定期对账。

**展开**：
- 池状态只保留一个权威来源。
- 坏块/退役块有明确状态迁移。
- 定期校验账本/容量。
- 构造“坏块未移除”的负例。

**收束**：坏块管理的核心不是“记下来”，而是“账本唯一、状态迁移可验证、容量损失可解释”。

### 链 10：NVMe 队列 → PRP/SGL → 完成

#### 第 1 层 · NVMe 的提交/完成骨架是什么？

**简答**：主机写 64 B 命令到 SQ，敲 SQ tail doorbell；控制器执行后写 16 B 完成项到 CQ、翻 phase、发中断；主机处理完敲 CQ head doorbell。

**展开**：
- Admin + 多个 I/O queue。
- SQ/CQ 独立，phase tag 区分新完成。
- doorbell 是 MMIO 寄存器。
- 多队列/大深度是 NVMe 的核心优势。

**追问**：PRP 和 SGL 有什么区别？

---

#### 第 2 层 · PRP 和 SGL 有什么区别？

**简答**：PRP 用物理页地址（PRP1/PRP2 + list），适合本地 PCIe；SGL 用通用 scatter-gather 表，支持任意长度/keyed/fabrics。

**展开**：
- PRP：页对齐（首尾除外），实现简单。
- SGL：更灵活，支持 NVMe-oF。
- 两者都要处理多段/对齐/零长度。
- 大 IO 常用 list/SGL。

**追问**：一条 NVMe 读怎么完成？

---

#### 第 3 层 · 一条 NVMe 读怎么完成？

**简答**：取命令 → 按 PRP/SGL 读 NAND/数据 → 写主机内存 → 写 CQ 完成项、翻 phase、中断 → 主机收尾。

**展开**：
- 控制器内部经过 HIL/FTL/FC。
- 完成状态含 phase/status/command id。
- 数据完整性可用 E2E/PI。
- 多队列并行/中断合并影响延迟。

**追问**：中断和轮询怎么选？

---

#### 第 4 层 · 中断和轮询怎么选？

**简答**：中断低延迟但有开销；轮询可预测、吞吐高但耗 CPU；数据面常轮询，控制面可用中断。

**展开**：
- 高 IOPS 数据面：轮询完成队列。
- 低频/控制：中断。
- 混合：中断唤醒 + 轮询批处理。
- 选择取决于延迟/CPU/功耗目标。

**收束**：NVMe 的性能来自“多队列 + 描述符 + 完成解耦”，不是单个 doorbell。

### 链 11：设计题：1 TB TLC / SLC cache / ZNS

#### 第 1 层 · 1 TB TLC + 1 GB DRAM 的 FTL 怎么选？

**简答**：4 KiB IU、页级映射、L2P 表放 DRAM；但 1 GiB 表会占满 1 GB DRAM，实际要更大 DRAM 或压缩/分层。

**展开**：
- 映射粒度：4 KiB 平衡表大小/WAF。
- L2P：DRAM 全表 + 小 cache。
- GC/WL：多流/温度、OP、后台配额。
- 可靠性：LDPC/read retry/PFA/PLP。

**追问**：L2P 表到底多大？1 GB DRAM 够吗？

---

#### 第 2 层 · L2P 表多大？1 GB DRAM 够吗？

**简答**：1 TB / 4 KiB × 4 B = 1 GiB；按 1 GB=1 GiB 刚好占满，没有空间给 cache/缓冲，实际不够。

**展开**：
- 表 + 数据缓存 + 元数据 + 命令队列都要 DRAM。
- 解决：更大 DRAM、8 KiB IU、压缩/分层映射、部分 cache。
- IU 变大 → WAF 可能升高。
- 需要按工作负载算总成本。

**追问**：要不要加 SLC cache？

---

#### 第 3 层 · 要不要加 SLC cache？

**简答**：消费级/突发写通常要；企业级看稳态和成本。SLC cache 提升突发性能，但占容量、增加 fold WAF/磨损。

**展开**：
- 写先落 SLC，空闲/满时 fold 到 TLC。
- cache 满后性能断崖。
- 掉电一致性要覆盖 SLC 数据。
- 企业级可能更看重稳态，不用大 SLC cache。

**追问**：ZNS 能替代 SLC cache/GC 吗？

---

#### 第 4 层 · ZNS 能替代 SLC cache/GC 吗？

**简答**：不能完全替代。ZNS 让主机顺序写、设备不做 GC，降低 WAF；但需要主机软件改造，随机写不适用。

**展开**：
- ZNS：zone/write pointer，顺序写。
- 设备不需要复杂 L2P cache/GC。
- 主机负责放置/回收。
- 代价：生态/软件复杂度，随机写不友好。

**收束**：设计题没有唯一答案；先定工作负载/QoS/成本，再选映射、cache、GC、ZNS。

### 链 12：项目复盘：缺陷 / 掉电测试 / 性能调优

#### 第 1 层 · 项目里最难的一个缺陷是什么？

**简答**：用复盘模板：现象、定位、根因、修复、回归；示例：FTL speed 测试中 ring 满 + drain stall 误判。

**展开**：
- 现象：长时间随机写后吞吐骤降/卡住。
- 定位：加计数器/日志，排除 NAND/FC。
- 根因：把“暂时满”当“永久 stall”。
- 修复：修正判据/唤醒路径；补负例。

**追问**：怎么证明修好了、怎么防回归？

---

#### 第 2 层 · 怎么证明修好了、怎么防回归？

**简答**：同负例从失败变通过 + UT/板端回归 + 计数器/日志证据；加断言/负例防回归。

**展开**：
- 复现负例，记录失败证据。
- 修复后同负例通过。
- UT + 板端 speed/功能回归。
- 加计数器/负例/断言。

**追问**：掉电怎么测？

---

#### 第 3 层 · 掉电怎么测？

**简答**：在写/GC/CP 的随机时刻断电，重启后校验已回执数据、恢复时间、日志/映射一致性；重复多轮。

**展开**：
- 受控继电器/电源开关。
- 记录断电时刻/阶段。
- 校验已回执数据（按 VWC/FUA 语义）。
- 检查 journal/CP 恢复、坏块、重复上电。

**追问**：性能怎么调？

---

#### 第 4 层 · 性能怎么调？

**简答**：先分段打点找瓶颈：host 接口/QD、写缓存、GC、L2P miss、NAND/ECC/CPU；再针对性优化。

**展开**：
- BOT QD=1：先换 UAS/NVMe 或增加内部并行。
- GC/WAF/OP：检查后台干扰。
- L2P cache 命中率。
- ECC/CRC CPU 占用、DMA、调度。

**收束**：项目复盘的答案 = 现象 + 证据 + 根因 + 修复 + 回归；不能只说“修好了”。
