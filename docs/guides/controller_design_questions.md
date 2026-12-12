# 存储主控设计问答

> 9 轮问答。每题：问题 → 一句话答案 → 解析 → 追问 → 追问答案。
> 先合上文档自己答，再看答案；答不出的题号旁写 `?`，最后集中讨论。
> 缩写只在全文首次出现时展开，之后一律用缩写；完整对照见附录 A。

## 怎么用

1. **先答后读**：看到题先写出 3~5 句预测，再对照下面的答案。
2. **答全**：一句话答案要能独立说清机制；解析里的列表是展开，不是第二套答案。
3. **追问要答**：每题的追问都附了答案；先自己答，再对照。
4. **卡住就标记**：题号旁写 `?`，汇总后统一讨论。
5. **缩写**：首现给全称，之后用缩写；附录 A 是完整对照。

## 目录

- 第 0 轮：全景与定位
- 第 1 轮：NAND 器件与协议
- 第 2 轮：FC 层
- 第 3 轮：FTL 映射与元数据
- 第 4 轮：GC / WL / 坏块 / 读恢复
- 第 5 轮：HIL 与主机接口
- 第 6 轮：调度与 QoS
- 第 7 轮：端到端可靠性
- 第 8 轮：取舍复盘与迁移
- 附录 A：缩写与术语表

## 第 0 轮：全景与定位

### 0.1 主控对主机隐藏了哪三件事？如果分别缺失，主机侧会看到什么现象？

主控隐藏地址翻译、可靠性、并行与调度三件事；缺失时主机会直接看到 NAND（Not-AND，与非闪存）的擦除/坏块限制、数据错误和性能崩塌。

- **地址翻译**：把主机的 LBA 变成 NAND 物理位置，并负责擦除、坏块和 GC。没有这一层，主机就要自己处理写前擦除和坏块替换，表现为写失败或性能骤降。
- **可靠性**：把 NAND 的原始误码率压到产品可接受的水平。ECC 纠随机位错，CRC/PI 发现 ECC 误纠和数据通路错误；如果只有 ECC 而没有检测层，错误可能被纠正成另一个合法码字，主机看到的就是静默读错。
- **并行与调度**：决定带宽和尾延迟。多通道、多 plane、队列和读优先让多个请求同时推进；如果只有单 die 串行，吞吐会被 tR/tPROG 限制，读延迟也会被后台 GC 拖长。

**追问：如果只缺可靠性、不缺地址翻译，主机看到的是“读失败”还是“读错数据”？**

两种都可能。ECC 不可纠 → 读失败；ECC 误纠且没有 CRC/PI（Protection Information，保护信息）兜底 → 静默读错。关键不是“有没有 ECC”，而是“有没有检测层 + 端到端校验”。

### 0.2 「翻译机 + 调度器 + 可靠性引擎 + 映射管理器」分别主要由哪层承担？边界画在哪？

翻译机 = HIL（Host Interface Layer，主机接口层）+ FTL（Flash Translation Layer，闪存转换层），调度器 = HIL/FTL/FC（flash channel controller，闪存通道控制器）的队列与仲裁，可靠性引擎 = FC 的 ECC/CRC + FTL 的 journal（日志）/checkpoint（检查点），映射管理器 = FTL。

- **翻译机**：HIL 把主机协议翻译成内部请求，FTL 把 LBA 翻译成 PBA/PAA。
- **调度器**：分布在 HIL、FTL、FC 三层；HIL 管主机队列和完成，FTL 管前台/后台工作项，FC 管 NAND 命令链。
- **可靠性引擎**：FC 做 ECC/CRC/加扰和 per-CW 状态，FTL 做 journal/checkpoint、读恢复和坏块决策。
- **映射管理器**：只在 FTL；把映射放进 FC 会让硬件承担策略，换 workload 时无法调整。

边界这样画：HIL 不碰 NAND 时序，FTL 不碰寄存器，FC 不做 L2P/GC。把时序放进 FTL 会让协议和器件耦合。

**追问：如果让 FC 直接做 L2P，会带来什么后果？**

硬件要维护映射表/GC 策略，复杂度和灵活性都变差；主流是把映射留在 FTL/固件，FC 只做执行。

### 0.3 数据面、控制面、可靠性面三条主线分别贯穿哪些模块？各举一条本仓的完整路径。

数据面走 host→HIL→FTL→FC→NAND；控制面管队列/门铃/完成/调度；可靠性面管 ECC/CRC、journal/checkpoint、GC/WL/BBT、read recovery。

- **数据面**：主机命令先由 HIL 拆成子请求，FTL 查 L2P/写缓冲/分配，FC 构链执行，完成后逐级回写状态。
- **控制面**：管提交、触发、完成和调度；SQ/CQ、doorbell、超时、会话代次、读优先和后台配额都在这一面。
- **可靠性面**：管 ECC/CRC、journal/checkpoint、GC/WL/BBT 和 read recovery。

掉电时最关键的是可靠性面，尤其是写路径的 program-before-map、journal/checkpoint 和完成语义；控制面要保证超时和会话代次不把迟到完成误配给新命令。

**追问：掉电时哪条线最关键？**

可靠性面最关键，尤其是写路径的 program-before-map、journal/checkpoint 和完成语义；控制面要保证超时/会话代次不误配。

### 0.4 主控固件与应用 / OS 编程最大的思维差异是什么？为什么「阻塞等待」在这里不可接受？

应用/OS（Operating System，操作系统）可以阻塞等 I/O；主控固件通常是单线程/事件驱动，阻塞会让所有通道、主机请求和后台任务一起停摆。

阻塞的代价不是“等得久”，而是占住唯一执行流：每轮主循环本来要推进 FC/FTL/后台，一旦睡眠，其他通道和主机请求都停摆。主控把等待拆成状态机步骤 + 完成回调 + 超时：每轮只推进一步，长延迟操作（tR/tPROG/GC）不能占住 CPU。即使有 RTOS，也要避免长时间占用共享通道；NAND 的等待应该由 FC 状态机推进，而不是让任务睡眠。

**追问：为什么不能用 RTOS（Real-Time Operating System，实时操作系统）任务阻塞等 NAND？**

本仓是单线程 superloop，没有抢占；阻塞会让 FC/FTL/后台全部停摆。即使有 RTOS，也要避免长时间占用共享通道。

### 0.5 NVMe、SATA AHCI、eMMC CMDQ、UFS 的提交—完成骨架有哪些共性？差异在哪一层？

共性都是“提交 → 触发 → 执行 → 完成 → 主机收尾”；差异在传输层、队列深度和完成机制。

| 接口 | 提交 | 完成 | 队列 |
|---|---|---|---|
| NVMe | SQ + doorbell | CQ + phase tag | 多队列，QD 大 |
| SATA AHCI | command list + PxCI | 中断/完成 | 单队列，NCQ 32 tag |
| eMMC CMDQ | Task Descriptor List + CMD44/45 | 完成 | 最多 32 任务 |
| UFS | UPIU + MCQ | 完成 | 多队列 |

共同点可以落到“提交与完成解耦”：主机把命令放进队列并触发，控制器异步执行，完成后写完成项/中断。差异在传输层、队列深度和完成机制：NVMe 用多队列和 phase tag，SATA 用单队列 + NCQ tag，eMMC 用任务描述符，UFS 用 UPIU + MCQ。BOT 是反例：CBW→data→CSW，同一接口一次一条命令，QD=1。

**追问：BOT（Bulk-Only Transport，仅批量传输）和 NVMe 在队列上的本质差别？**

BOT 是 CBW（Command Block Wrapper，命令块封装）→data→CSW，同一接口一次一条命令，QD（Queue Depth，队列深度）=1；NVMe 多队列/多 tag，能真正并发。

### 0.6 消费级、企业级、移动、嵌入式的需求差异如何映射到架构选择？本仓属于哪一类？

消费级重成本/突发性能，企业级重 endurance/QoS（Quality of Service，服务质量）/PLP（Power Loss Protection，掉电保护），移动重功耗/小尺寸，嵌入式重成本/稳定；本仓是学习型嵌入式平台。

- **消费级**：重成本和突发性能，用 SLC cache 换突发写，通常没有 PLP。
- **企业级**：重 endurance、稳态 QoS 和 PLP，用更高 OP、LDPC、双端口/多路径。
- **移动**：重功耗和小尺寸，用 UFS 多队列和低功耗设计；性能目标偏向能效而不是峰值 IOPS。
- **嵌入式**：重成本和稳定，用 eMMC、宽温器件；启动可靠性和长期供货比峰值性能重要。

本仓是学习型嵌入式平台：单通道、SLC、USB BOT、无 DRAM，不能按企业级标准要求。

**追问：企业级为什么要更高 OP 和 PLP？**

更高 OP 降低稳态 WAF（Write Amplification Factor，写放大因子）/尾延迟、提升 endurance；PLP 保证掉电后已回执数据不丢。消费级通常用成本换这些。

### 0.7 本仓选择 DRAM-less 是平台限制还是主动取舍？它分别给 FTL、HIL、FC 带来什么约束？

两者都有：平台没有 DRAM、SRAM（Static Random Access Memory，静态随机存取存储器）装不下 4 MiB 表，所以必须 DRAM-less；但“NAND 全表 + SRAM region（映射区间）cache + journal/checkpoint”是主动设计。

- **FTL**：L2P 表在 NAND，SRAM 只缓存 64 region × 2 KiB；miss 要读 NAND，脏行要回写并记 journal，掉电恢复要保证目录和 region 一致。
- **HIL**：延迟更长且波动，VWC、超时和完成语义要匹配；读 miss 时主机不能假设固定延迟。
- **FC**：要高效支持元数据页读写，本仓用描述符链和 CW 级访问；元数据页读写频率高，不能按普通数据页慢路径处理。

如果给外置 DRAM，先改 FTL：L2P 全表进 DRAM，region cache 的 miss/回写路径首先简化，HIL/FC 接口基本不变。

**追问：如果给你外置 DRAM，你会先改哪一层？**

先改 FTL。L2P 全表进 DRAM，region cache 的 miss/回写路径首先简化；HIL/FC 接口基本不变。

## 第 1 轮：NAND 器件与协议

### 1.1 从 channel → CE → LUN → plane → block → page → CW，哪些层级可独立并行？哪些操作必须串行？

不同 channel、LUN（Logical Unit，逻辑单元）/die、同 die 不同 plane 可并行；同一总线/CE（Chip Enable，片选）的命令、同一 plane 的 program/read 必须串行。

- **可并行**：不同 channel 有独立总线和片选；不同 LUN/die 可以各自执行命令；同 die 不同 plane 可以并行 program/read，但受命令序列和状态约束。
- **同 channel 多 CE**：共享数据总线，只能交错发命令，数据传输出串行，不能把带宽翻倍。
- **必须串行**：同一总线/CE 的命令、同一 plane 的 program/read、块内未擦先写。
- **cache read/program**：让数据传输和内部操作重叠，但不改变“同一资源串行”的本质。

带宽上限 ≈ 并行度 × 页大小 / 操作时间；实际还要减去总线、ECC/CPU、功耗和调度的限制。

**追问：为什么同一 channel 的多 CE 不能真正并行？**

它们共享数据总线和片选时序；可以交错发命令，但数据传输出串行，不能把总线带宽翻倍。

### 1.2 读、编程、擦除的物理机制与不对称性，如何决定 FTL 的写路径与垃圾回收（GC）设计？

读单位页、编程单位页、擦除单位块；编程只能 1→0、擦除恢复 1；tPROG/tBERS 远大于 tR，所以 FTL 必须异地更新。

- **读**：以页为单位，tR 决定读延迟；tR 期间同一 die 不能读，但其他 die/channel 可以推进。
- **编程**：以页为单位，只能 1→0，tPROG 远大于 tR；写吞吐受 program 限制，需要多 die/plane 并行隐藏。
- **擦除**：以块为单位，tBERS 最大；擦除粒度大于写粒度，是 FTL 存在的根本原因。

这决定了 FTL 不能原地覆写：改一页要写新页，再改映射，旧页等 GC。写路径因此变成“分配新页 → program → 成功后改 L2P/journal”。

**追问：如果 tPROG 远大于 tR，对调度有什么影响？**

写吞吐上限受 tPROG 约束；要靠多 die/plane 并行、写缓冲和读写优先级来隐藏，不能只靠提高 QD。

### 1.3 一次页读在总线上经过哪些阶段？tR 期间 FC / FTL 可以做什么？

命令/地址 → tR 等待 → 数据输出；tR 期间同一 die 不能读，但 FC/FTL 可以推进其他 die/channel/plane 和准备下一条链。

1. **命令/地址**：发 00h + 列/行地址 + 30h；CLE/ALE 区分命令和地址，地址分多个周期锁存。
2. **tR 等待**：等 R/B# 或轮询状态，器件内部完成 tR 后才输出数据；tR 期间同一 die 不能接受下一条读。
3. **数据输出**：FC 用 RE# 读出数据，做 ECC/CRC；FTL 可以推进其他 die/channel/plane 或准备下一条链。
4. **cache read**：当前页输出时启动下一页内部读，重叠数据传输和下一页 tR；不能把单页 tR 变短。

失败模式：把 tR 当成 CPU 阻塞等待，会饿死其他 die 和主机请求；正确做法是状态机 + 完成回调。

**追问：cache read 能隐藏 tR 吗？**

能重叠“当前页数据传输”和“下一页内部读”，但不能把单页 tR 变短；没有后续读时收益有限。

### 1.4 ECC 与器件的契约是什么？为什么原始误码率要压到 1e-15 级别？ECC 失败后还有哪些层？

器件保证在寿命/温度/时序范围内 RBER 不超过 ECC 可纠范围；主控把 UBER 压到目标（消费约 1e-15，企业约 1e-16 或更低）。

1e-15 不是 NAND 的物理常数，而是按产品等级和规范定的 UBER 目标；器件只承诺 RBER 在 ECC 可纠范围内，主控要保证全生命周期内纠错后仍达标。

ECC 纠随机位错，CRC 抓数据通路错误和 ECC 误纠，RAID/副本兜底整片失效。ECC 失败后按成本递增恢复：read retry/调阈值 → 软判决/RAID → 重读搬移 → 标坏。FC 报 per-CW 状态和 ECC 位数，FTL 决定搬移/标坏。

失败模式：只做 ECC 不做 CRC/PI，ECC 误纠会变成静默读错；把 1e-15 当成企业级目标也是常见误读。

**追问：ECC 失败后为什么先 read retry，而不是直接标坏？**

多数失败是阈值漂移/读干扰，可通过调整读电压恢复；标坏代价高，会消耗 Spare（备用区）和容量。

### 1.5 ONFI 与 Toggle 的区别是什么？命令集与时序中哪些必须查原文，不能只看二传手？

ONFI（Open NAND Flash Interface，开放 NAND 接口）是开放标准，Toggle 是另一套接口方向；命令码、地址周期、状态位、时序、read retry、multi-plane 序列都必须查原文。

两者的电气、时序、命令细节不同，不能混用参数；同一命令在不同代 ONFI 上也可能语义不同，命令码、地址周期数、状态位、timing mode、cache/multi-plane 序列都要查 datasheet/ONFI 原文。

本仓 `onfi_1_0.h` 是本地映射，事实仍以器件 datasheet 为准。二手博客容易漏版本/器件差异；同一命令在不同代 ONFI 上可能语义不同。

失败模式：只看“能跑通”不能证明时序参数对；余量不足可能表现为偶发地址/擦除失败。

**追问：为什么“能跑通”不能证明时序参数对？**

跑通只说明当前温度/电压/样本下没暴露问题；时序余量不足可能表现为偶发地址/擦除失败，必须按 datasheet 和压力测试验证。

### 1.6 multi-plane 为什么能提升带宽？地址、命令、状态各有哪些额外约束？

multi-plane 让一条命令同时操作多个 plane，页大小/并行度翻倍；约束在地址位、命令序列、每 plane 状态和时序/功耗。

代价是地址位、命令序列、每 plane 状态和时序/功耗约束更多。

地址上要用 plane 位；命令上要切换 plane、发 program/read 确认序列；状态上要按 plane 聚合，不能只看一个状态字节。cache program 还要看 FAILC；并行操作可能受总线、功耗和 ECC 吞吐限制。

失败模式：把 multi-plane 当成线性带宽翻倍；实际受 die/plane 数、总线、ECC/CPU 和调度限制，plane 数增加也可能被单通道瓶颈吃掉。

**追问：multi-plane 是否总能线性提升带宽？**

不能。受 die/plane 数、总线、ECC/CPU、功耗和调度限制；plane 数增加也可能被单通道瓶颈吃掉。

### 1.7 cache read / cache program 解决什么问题？本仓为什么「受限」使用？

cache read/program 让数据传输与内部读/编程重叠，提升吞吐；本仓受限使用是因为器件/时序约束、单通道、复杂度和一致性。

cache read 让当前页数据输出时启动下一页内部读；cache program 让当前页编程时接收下一页数据。两者都把“数据传输”和“内部操作”重叠，提升吞吐。

本仓受限使用是因为单通道、器件/时序约束、状态位更多、掉电一致性更复杂；ADR-15 只做受限流水线，不追求满血 cache 模式。cache program 要看 ARDY/FAILC，不能只看 FAIL。

失败模式：只看 FAIL 漏掉 FAILC，会把中间页失败静默当成功；cache 序列掉电可能留下半写页。负例：注入 FAILC=1 但 FAIL=0，上层应报失败。

**追问：受限使用牺牲了什么？**

牺牲峰值吞吐，换实现复杂度、状态正确性和掉电一致性；在单通道学习平台上收益有限。

### 1.8 读干扰、保持性、磨损、坏块四类可靠性问题，分别由哪一层缓解？

读干扰→FTL 读计数/scrub/PFA/搬移；保持性→ECC/refresh/温度预算；磨损→WL；坏块→BBT/Spare/隔离。

读干扰来自读操作累积的干扰，保持性是电荷随时间/温度泄漏，磨损是 P/E 循环导致的退化，坏块是出厂或运行期产生的不可用块。

FC 提供 ECC/CRC、per-CW 状态和 ECC 位数；FTL 根据趋势决定 scrub、搬移、标坏、退役；HIL 把最终错误映射成主机可见的 sense。温度/读计数是 PFA 的重要输入。

失败模式：读干扰累积但没搬移，最终不可纠；坏块没有隔离，会被当 Free 使用。负例：对同一块反复读，ECC 位数应上升并触发 PFA/scrub。

**追问：FC 和 FTL 在可靠性上的边界是什么？**

FC 负责“纠/检/报”，FTL 负责“决策”（搬移/标坏/恢复）；FC 不做介质管理策略。

### 1.9 时序模式（timing mode）改变什么？主控如何选择并验证它？

timing mode 改 AC 参数（tRC/tREA/tWP 等），决定总线能跑多快；按电压域/器件 datasheet 选表，启动保守、确认后切高速。

主控把 ONFI 参数换算成 FMC PCC 的 Setup/Wait/Hold/HiZ；mode 越高，对电压和板级余量要求越高。

启动先用保守 mode 0，确认器件和板级余量后再切 mode 5；失败要回滚低速，不能让启动依赖高速。验证靠读 ID/状态、压力测试/错误率，不是编译通过。

失败模式：时序余量不足可能表现为偶发地址/擦除失败；切 mode 5 失败不回滚，会让启动/恢复路径不稳定。

**追问：切 mode 5 失败怎么办？**

先恢复低速 FMC，再把 NAND 回 mode 0；回滚失败只告警。启动/恢复路径本来就不依赖高速，所以还能继续。

## 第 2 轮：FC 层

### 2.1 FC 的职责边界是什么？哪些事必须由硬件或软 FC 做，哪些留给 FTL？

FC 把“命令 + 描述符链”变成 NAND 总线时序，做 ECC/CRC/加扰/DMA/状态回写；FTL 决定访问哪些 CW、LBA→PBA、GC/映射。

FC 的职责是执行，不是策略：它把 FTL 构好的命令和描述符链翻译成 NAND 时序，做 ECC/CRC/加扰/DMA，并把 per-CW 状态/ECC 位数回写。它不决定访问哪些 LBA、不做 GC、不做坏块替换。

边界这样画：FTL 决定访问哪些 CW、数据 buffer、方向和 ECC 模式；FC 只负责“怎么在总线上完成”。这样换 NAND 器件或换硬件 FC 时，FTL 的映射/GC/恢复逻辑不用重写。

失败模式：让 FC 直接做 L2P/GC，会把策略固化到硬件，换 workload 时无法调整；让 FTL 碰寄存器/时序，会把协议和器件耦合。

**追问：如果让 FC 直接做 L2P，会带来什么后果？**

硬件要维护映射表/GC 策略，复杂度和灵活性都变差；主流把映射留在 FTL/固件，FC 只做执行。

### 2.2 三套地址 LBA / PBA / PAA 各属于谁？为什么不能混用？跨边界只允许在哪里转换？

LBA 是主机逻辑地址，PBA 是系统物理地址（含 ch/ce/lun/block/page/plane/cw），PAA 是芯片阵列地址（无 ch/ce，字段序不同）。

LBA 是主机看到的逻辑块地址，PBA 是系统内的物理块地址（含 ch/ce/lun/block/page/plane/cw），PAA 是芯片内的阵列地址（不含 ch/ce，字段序按 datasheet）。三者语义不同，不能混用。

跨边界只允许在 FTL 的单一漏斗转换：LBA→PBA 在映射层，PBA→PAA 在交给 FC 前。现场手写位操作会把字段序/位宽写错，而且错误地址仍可能落在合法值域，编译和断言都不报。

失败模式：交换 page/plane 字段，地址仍合法但读回错页；如果测试只校验命令成功、不比对读回数据，就会漏掉。

**追问：为什么 PBA 和 PAA 的字段序要故意不同？**

PBA 要适配系统拓扑和 FTL；PAA 必须遵守器件 datasheet 的行/列地址编码。两者是不同语义，不能为了“看起来一样”而合并。

### 2.3 一个 CW 里 META / CRC / USER / ECC parity 如何布局？为什么这个布局决定了很多上层设计？

528 B CW = META（Metadata，元数据）4 B + CRC 4 B + USER（User Data，用户数据区）512 B + parity 8 B；ECC 覆盖 META+CRC+USER，CRC 覆盖 USER。

- **META 4 B**：记录本 CW 的扇区 LBA，可用于 P2L/全盘重建；META 和 PAA 必须自洽。
- **CRC 4 B**：覆盖 USER，抓数据通路错误和 ECC 误纠；CRC 本身由 ECC 保护，不自我覆盖。
- **USER 512 B**：用户数据；CRC 只覆盖这一段，ECC 覆盖 META+CRC+USER。
- **parity 8 B**：ECC 校验；ECC 覆盖 META+CRC+USER，flat CW 编号让位图和描述符简单。

失败模式：CRC 字段不参与 ECC 保护，CRC 错误本身无法被发现；META 和 PAA 不一致，恢复时会把数据挂到错误 LBA。

**追问：为什么 CRC 字段不自我覆盖？**

CRC 覆盖 USER 即可检测用户数据错误；CRC 字段本身由 ECC 保护。若 CRC 覆盖自己，会形成自指，没有额外检测能力。

### 2.4 描述符链执行模型如何表达「读哪些 CW、写到哪里、完成后通知谁」？

命令对象持 ch/ce/lun/PAA/方向/ECC 模式；描述符逐 CW 给出 buffer、CW 位图、状态/ECC 回写；完成后 FC 写 per-CW 状态并触发完成。

- **命令对象**：保存 ch/ce/lun/PAA、方向、ECC 模式和链头；它定义这次访问的物理目标和执行方式。
- **描述符**：逐 CW 给出数据 buffer、CW 位图、状态/ECC 计数；FTL 构链，FC 按描述符执行。
- **完成**：FC 把 per-CW 状态写回描述符/完成队列；FTL 只看到“哪个 CW 成功/失败/ECC 位数”，才能定位坏 CW、做读恢复或精确标坏。

**追问：为什么描述符要自带 per-CW 状态，而不是只报命令级成败？**

NAND/ECC 错误是 per-CW 的；没有 per-CW 状态，FTL 无法定位坏 CW、做读恢复或精确标坏，只能整命令重试。

### 2.5 命令、描述符、数据缓冲分别归谁？为什么「池满」不能作为正确性判据？

命令、描述符、数据 buffer 各有唯一 owner/生命周期；池满只是资源压力，不是正确性判据。

命令、描述符、数据 buffer 各有唯一 owner 和生命周期：分配时记录归属，释放后不得再访问。池满只是资源压力，不是正确性判据；正确性靠不变量、账本和负例。

常见错误是 double free、泄漏、释放后访问；这些会静默破坏别的请求，最后只表现为“池满/越界”这种晚期症状。C12 的判据是：能用状态不变量直接判错，就不要用池满做代理。

失败模式：泄漏一个 buffer 让池提前满；如果系统只报“池满”而不报泄漏，说明判据没有区分力。

**追问：怎么构造一个“池满但正确性已经坏了”的负例？**

故意泄漏一个 buffer，让池提前满；如果系统只报“池满”而不报泄漏，说明判据没有区分力。用账本/引用计数抓真因。

### 2.6 队列 + 门铃 + 完成这套骨架在 FC 内部如何体现？与 HIL 的队列有何不同？

FC 内部有提交/完成队列、调度器和命令链；HIL 的队列是主机协议队列（BOT 单命令或 NVMe SQ/CQ）；FC 队列是设备内部执行队列。

- **HIL 队列**：面向主机命令（BOT 单命令或 NVMe SQ/CQ），tag 空间/完成语义由主机协议决定。
- **FC 队列**：面向 NAND 命令/描述符链，调度器决定先跑哪条链、哪个 die/plane，完成回写 per-CW 状态。

host 命令可能拆成多个子请求/多条 FC 链，所以 HIL 的 tag 不能直接当 FC 的 tag 用；完成语义、错误映射和所有权都不同。

**追问：为什么 HIL 的队列不能直接当 FC 队列用？**

host 命令可能拆成多个子请求/多条 FC 链；完成语义、tag 空间、错误映射都不同。直接复用会混淆所有权和完成配对。

### 2.7 数据路径上 ECC 编解码、加扰、CRC 的先后顺序是什么？各自防什么错误？

写：META→CRC→加扰→ECC→NAND；读：ECC→解扰→CRC→META。ECC 纠随机位错，CRC 抓数据通路/误纠，加扰均衡图案。

写路径是 META→CRC→加扰→ECC→NAND；读路径反向：ECC→解扰→CRC→META。加扰在 ECC 前，parity 不参与加扰；CRC 覆盖 USER，ECC 覆盖 META+CRC+USER。

顺序反了会白做或漏检：先 ECC 后加扰会破坏码字结构；加扰 parity 会让解码前无法恢复；CRC 在 ECC 前会抓不到 ECC 误纠。ECC 纠随机位错，CRC 抓数据通路/误纠，加扰均衡图案。

失败模式：只做 ECC 不做 CRC，误纠会静默通过；加扰种子读写不一致，读回数据不可用。

**追问：为什么加扰不能放在 ECC 之后？**

parity 在 ECC 后生成；如果加扰 parity，解码前无法恢复，且会破坏 ECC 的码字结构。加扰必须在编码前。

### 2.8 DMA 与 PIO 的取舍是什么？换平台时哪部分必须重写？

DMA 适合整页/多段大数据，省 CPU；PIO（Programmed I/O，程序化 I/O）适合状态/Feature/小传输；换平台时 FMC/MDMA（Master Direct Memory Access，主直接内存访问）/时序/缓存维护要重写。

- **DMA**：适合整页/多段大数据，省 CPU；但要处理 cache 一致性/对齐/完成。
- **PIO**：简单、低延迟，适合状态/Feature/小传输；不需要 DMA 描述符和 cache 维护。

本仓页数据走 MDMA，短传输走 PIO；FC 页缓冲在 AXI_NOCACHE。换平台时 FMC/MDMA/时序/缓存维护要重写，上层的描述符/命令语义可以保持。

**追问：DMA 场景下为什么必须清 cache？**

CPU 写的数据可能还在 D-Cache（Data Cache，数据缓存），DMA 读到旧内存；DMA 写回后 CPU 也可能读到旧 cache。要 clean/invalidate 或用 non-cacheable 缓冲。

### 2.9 NAND UOP 引擎与 FMC 后端如何分工？软件 FC 与真实硬件 FC 的对应关系是什么？

UOP（micro-operation，微操作）引擎把 ONFI 命令序列拆成状态机步骤，FMC 后端负责寄存器/时序/DMA；软件 FC 用 C 复现硬件 FC 的描述符/队列/ECC/CRC。

UOP 引擎把 ONFI 命令序列拆成状态机步骤：发命令码、发地址周期、等 R/B#、读写数据、检查状态。FMC 后端负责寄存器/时序/DMA；真实硬件 FC 会把描述符执行、ECC、DMA 下放。

稳定契约是命令/描述符/状态，不是具体实现；换硬件 FC 时，FTL 的映射/GC/调度和 HIL 的协议层保留，软件 ECC/CRC/描述符执行/时序等待可以删掉。

失败模式：UOP 回跳守卫/超时判据错，会卡死或永久 BUSY；把具体后端寄存器暴露给上层，会让换平台变成重写 FTL。

**追问：如果给你真实硬件 FC，哪些代码可以删？**

软件 ECC/CRC/描述符执行/时序等待可以下放；FTL 的映射/GC/调度和 HIL 的协议层保留。接口字段保持不变。

## 第 3 轮：FTL 映射与元数据

### 3.1 为什么需要 FTL？如果 NAND 可以原地覆写，FTL 还需要保留哪些功能？

FTL 解决异地更新：L2P 映射、空间管理（GC/WL）、坏块、掉电恢复、写缓冲；如果 NAND 能原地覆写，映射/GC 需求会大幅下降。

没有 FTL，主机文件系统就要自己处理擦除、坏块替换和 GC，成本和复杂度都不可接受；FTL 把这些介质管理收进设备内部。

如果 NAND 可以原地覆写，L2P 映射和 GC 的大规模搬移会大幅简化；但坏块管理、WL、ECC/恢复、掉电一致性仍然需要，只是形态更简单。

失败模式：把 FTL 只当成“地址翻译”，忽略空间管理和恢复，会导致写放大、坏块扩散和掉电丢数据。

**追问：如果 NAND 可原地覆写，FTL 最不需要哪部分？**

最不需要 L2P 映射和 GC 的大规模搬移；但坏块管理、WL、ECC/恢复仍然需要，只是形态更简单。

### 3.2 映射粒度有哪些主流方案（块级、页级、混合、CW 级）？本仓为什么选 CW 级页映射？代价是什么？

块级表小、WAF 高；页级表大、WAF 低；混合用 log block 折中；本仓选 CW 级页映射，IU（Indirection Unit，映射单元）=1 CW，表 4 MiB，换取低 WAF。

代价是表不能全放 SRAM，需要 cache、miss 延迟、脏行回写和 journal/checkpoint。1 TB / 4 KiB × 4 B = 1 GiB 表；1 GB DRAM 刚好占满、实际不够。

失败模式：IU 过小表爆炸；IU 过大整 IU 更新，WAF 上升。

**追问：CW 级映射的代价是什么？**

表更大（4 MiB）且不能全放 SRAM，需要 region cache、miss 延迟、脏行回写和 journal/checkpoint；元数据复杂度上升。

### 3.3 L2P 表放 DRAM、放 NAND、还是用主机内存缓冲（HMB）？DRAM-less 的 region cache 如何工作？

DRAM 全表低延迟但成本高；NAND 全表 + SRAM cache 是 DRAM-less；HMB（Host Memory Buffer，主机内存缓冲）借主机 DRAM 做 cache，需要主机支持。

- **DRAM 全表**：延迟低，但成本高；有 DRAM 时首选，L2P 全表进 DRAM，miss 几乎为零。
- **NAND 全表 + SRAM cache**：DRAM-less，本仓用 64 region × 2 KiB = 128 KiB cache，覆盖 16 MiB 逻辑空间；miss 读 NAND region，脏行回写 + journal。
- **HMB**：借主机 DRAM 做可重建的 cache，需要主机支持；不适合 journal 唯一副本。

**追问：为什么 HMB 不能放 journal 的唯一副本？**

HMB 在主机掉电/复位时可能丢失；journal 的唯一副本必须在本设备可恢复的介质上，否则掉电后无法重建。

### 3.4 L2P cache 命中、未命中、脏行回写的完整路径是什么？CLOCK 替换为什么适合本仓？

命中直接读 entry；miss 选 victim（回收牺牲块），脏行先回写/记 journal，再读 region；CLOCK 用引用位做 second-chance，开销小。

CLOCK 的引用位会在一轮扫描后清零，不需要维护完整 LRU 链表，适合 SRAM 的大小和扫描型访问。脏行回写要遵守 WAL 次序：先记 journal，回写成功后再 commit；回写/恢复都要幂等。

失败模式：脏行回写掉电，目录已更新但数据未落盘；恢复不能把半更新当有效。

**追问：脏行回写时掉电怎么办？**

回写前/后都要有 journal/checkpoint 保证可恢复；program-before-map 和幂等恢复。未完成的回写不能留下“目录已更新但数据未落盘”的状态。

### 3.5 元数据目录为什么把 append 与 commit 分离？live 位图解决什么问题？启动时如何 lookup？

append 先写新映射/日志，commit 原子更新目录，使新位置生效；live 位图标记有效 region，供 GC/恢复；启动 lookup 走目录→region→entry。

- **append**：先写新映射/日志，让写路径不必每次原子更新整张目录。
- **commit**：原子更新目录，使新位置生效；失败/掉电时旧目录仍指向旧数据。
- **live 位图**：记录哪些 region 有有效数据，GC 用它选 victim，不需要全盘扫描。
- **启动 lookup**：按目录→region→entry 查找；未 commit 的数据不会被当有效。

失败模式：append 了但没 commit，掉电后新映射不可见，未 commit 的数据成为孤儿/无效页；恢复不能把半成品当有效。

**追问：append 了但没 commit，掉电后会发生什么？**

新映射不可见，旧映射仍有效；未 commit 的数据可能成为孤儿/无效页，由 GC 回收。恢复不能把半成品当有效。

### 3.6 Journal 与 Checkpoint 各解决什么问题？为什么是「全量快照 + 增量日志」？截断顺序为什么重要？

journal 记增量，checkpoint 做全量快照；全量+增量让恢复时间/空间有界；checkpoint 必须先持久化，才能截断 journal。

恢复顺序是加载 checkpoint → 回放 journal → 校验；journal 容量 ≈ 条目速率 × 最长 checkpoint 间隔 × 安全系数，太大恢复慢，太小频繁 checkpoint。checkpoint 写一半掉电时，旧 checkpoint + journal 仍然有效。

失败模式：截断顺序反了会丢 checkpoint 之后的更新；journal 满了不强制 checkpoint，会阻塞写入或丢日志。

**追问：checkpoint 写一半掉电怎么办？**

旧 checkpoint 仍有效，journal 保留；新 checkpoint 用版本/epoch 标记，只有完整写完才切换。恢复时选最新完整版本。

### 3.7 「先编程后映射」（program-before-map）保证了什么？哪些顺序反了会丢数据？

先写数据页，成功后才更新 L2P/journal；反了会把 LBA 映射到未写/写失败的页，读回旧数据或垃圾。

反过来先改 L2P 再 program，失败/掉电后 L2P 会指向未写页，读回垃圾；旧数据可能已被覆盖/无效，无法回退。journal 要先于内存 L2P，checkpoint 要先于 journal 截断，每个掉电窗口都要能恢复。

失败模式：映射先行；恢复时 L2P 指向失败页。负例：编程成功/映射未入账时掉电，恢复后 L2P 应指向旧或新有效页，不能指向失败页。

**追问：为什么不能先改 L2P 再写数据？**

写失败/掉电后 L2P 指向未写页，读回垃圾；旧数据可能已被覆盖/无效，无法回退。program-before-map 是避免“映射先行”的关键顺序。

### 3.8 掉电恢复如何重建 L2P？Checkpoint、Journal、全盘扫描各在什么时候使用？

正常启动加载 checkpoint → 回放 journal → 校验；journal/checkpoint 损坏或介质版本不符时，做全盘扫描/重建。

- **Checkpoint**：提供基线映射和状态，限制 journal 长度。
- **Journal**：回放 checkpoint 之后的增量，恢复时间有界。
- **全盘扫描**：journal/checkpoint 损坏、L2P 日志区失效、介质版本/拓扑变化时兜底；读 META 反查 L2P，最慢。

**追问：全盘扫描什么时候必须用？**

journal/checkpoint 丢失或损坏、L2P 日志区失效、介质版本/拓扑变化导致无法信任元数据时；它是最后兜底。

### 3.9 分配器、BST、Super Block 如何配合？Free / OP / Spare / Closed 为什么分池？三级水位如何影响 GC？

allocator 从 Free/OP/Spare/Closed 池分配；BST（Block State Table，块状态表）记录块状态/有效 CW/擦除/读计数；SB（Super Block，超级块）跨 plane 条带；分池防止坏块/OP 被宿主写占用，水位触发 GC。

- **分配器**：从 Free/OP/Spare/Closed 池分配；分池防止坏块/OP 被宿主写占用。
- **BST**：记录块状态/有效 CW/擦除/读计数，是块状态/计数的真值。
- **SB**：跨 plane 条带，是写入单元；水位低触发普通/紧急 GC。
- **OP vs Spare**：OP 是性能和寿命预算，Spare 是坏块替换；混用会让坏块吃掉性能 OP，或 GC 吃掉替换余量。

**追问：为什么 OP 和 Spare 不能混在一个池里？**

OP 是性能和寿命预算，Spare 是坏块替换；混用会让坏块吃掉性能 OP，或 GC 吃掉替换余量，容量/性能不可解释。

### 3.10 PBA 与 PAA 为什么只允许在单一漏斗转换？现场手写位操作会出什么问题？

PBA/PAA 字段序和归属不同，手写位操作容易写出“合法但错误”的地址；只允许在 FTL 边界用 helper 转换。

PBA 的字段序服务系统拓扑：ch/ce/lun/block/page/plane/cw 的排列要让 FTL 能按拓扑选 die/plane；PAA 的字段序服务器件 datasheet：行/列地址必须按芯片要求编码，plane 位在特定位置。

两套坐标混用时，字段序/位宽写错仍可能落在合法值域，编译和断言都不报；只有读回数据比对或地址随机测试才能发现。C9 要求唯一编码点，就是为了把这种错误变成编译错误或单点可查。

失败模式：交换 page/plane 字段，地址仍合法但读回错页；测试只校验命令成功、不校验读回数据，就会漏掉。

**追问：怎么构造一个“地址写反但测试仍通过”的负例？**

把 page/plane 字段互换，构造两个不同地址；如果测试只校验“命令成功”而不校验读回数据，就会漏掉。必须做地址随机 + 数据比对。

### 3.11 介质布局版本不匹配时如何处理？为什么不能「兼容着用」？

版本不匹配时首启格式化；旧/新元数据布局字段含义不同，强行兼容会静默误读。

介质布局包含版本号、拓扑哈希和字段偏移；版本不匹配时，旧固件可能把新字段当保留位，新固件也可能按新偏移读旧数据，结果都是静默误读。

格式化是破坏性的，但比静默损坏安全：至少用户知道数据没了，而不是读到错误映射。升级路径要做数据迁移，或者明确告知必须格式化；只有字段含义/偏移/版本完全兼容、且能安全映射时，才允许兼容读取。

失败模式：版本不匹配强行挂载，L2P/目录字段错位，读回错误映射；格式化前没有告知，用户数据丢失。

**追问：什么情况下可以“兼容读取”而不格式化？**

只有布局字段含义/偏移/版本完全兼容，且能从旧布局安全映射到新布局时；否则宁可拒绝/格式化，不要猜。

## 第 4 轮：GC / WL / 坏块 / 读恢复

### 4.1 GC 的触发条件、受害者选择、有效页迁移、回收收益如何计算？

Free 低于水位、写路径紧急或后台周期触发；victim 按有效页少/收益高/年龄选；迁移有效页→更新映射→擦除→归还 Free。

- **触发**：Free 低于水位、写路径紧急、后台周期任务。
- **victim**：不能只看有效页少，还要看搬移成本、擦除次数、年龄和冷热。
- **迁移**：读有效页→写新页→改 L2P/journal→擦除整块→归还 Free。
- **收益**：释放空间 − 搬移成本；GC 和前台共享通道/ECC/CPU，所以要配额。

失败模式：只按“有效页最少”选 victim，会反复搬热数据，WAF/磨损更差；GC 没有配额会拖垮读延迟。

**追问：为什么不能只按“有效页最少”选 victim？**

还要看搬移成本、擦除次数、冷热和 QoS；只看有效页少可能反复搬热数据，WAF 和磨损更差。

### 4.2 写放大（WAF）的定义与来源是什么？预留空间（OP）为什么能降低 WAF？10% OP 的取舍是什么？

WAF = NAND 写入 / 主机写入；GC 搬移、元数据、SLC folding、非对齐是主要来源；OP 降低 victim 有效比例，从而降低 WAF。

设 victim 有效页比例为 u，稳态 WAF ≈ 1/(1-u)；均匀随机 + greedy 下 u ≈ 1/(1+OP)，所以 WAF ≈ 1+1/OP。10% OP 理论稳态上限约 11；OP 越大 WAF/尾延迟越低，但可用容量越小。10% 是本仓选择，不是行业唯一值。

失败模式：宣称 WAF=1，忽略 GC/元数据；只按平均值判断，不看稳态和 workload。

**追问：为什么 WAF 不是 1 就说明设计有问题？**

GC/元数据必然带来额外写入；WAF=1 只在不更新、不 GC 的理想场景。实际要看稳态 WAF 和 OP/工作负载。

### 4.3 动态磨损均衡与静态磨损均衡的区别是什么？本仓何时搬移冷数据？

动态 WL 搬移高擦除块的数据到低擦除块；静态 WL 定期搬冷数据，防止冷块长期不动；本仓用擦除计数/温度分区/后台迁移。

动态 WL 的成本低，因为它在写路径顺带做：选一个高擦除块，把数据搬到低擦除块，不需要额外扫描。静态 WL 要主动找冷块，搬移本身是额外 NAND 写入，所以会增加 WAF。

本仓用热冷双 open SB + 擦除计数：热数据进热 SB，冷数据进冷 SB；静态 WL 用低配额，在后台慢慢搬，避免和前台/GC 抢带宽。目标是最坏擦除次数可控，而不是平均值好看。

失败模式：只看平均擦除次数，冷块长期不动，最坏块先坏；静态 WL 搬得太猛，WAF 和前台延迟变差。

**追问：静态 WL 为什么可能增加 WAF？**

搬冷数据本身是额外 NAND 写入；要用低频率/低配额做，换取寿命均衡，不能无限搬。

### 4.4 出厂坏块、运行期坏块、Block Sparing 各在何时介入？坏块表（BBT）如何持久化？

出厂坏块在 OOB（Out-of-Band，带外区）标记，扫描时先读后擦；运行期操作失败且重试无效→标坏/隔离/搬移；Block Sparing 用 Spare 替换；BBT 多副本持久化。

- **出厂坏块**：在 OOB 标记，扫描时先读后擦，建立 BBT。
- **运行期坏块**：program/erase/read 失败且重试无效，就标坏/隔离/搬移有效数据；坏块不得回 Free Pool。
- **Block Sparing**：用 Spare 按 plane 替换，消耗 Spare/OP，容量损失要可解释。
- **BBT 持久化**：多副本 + 版本/校验，掉电后能一致恢复；恢复时可以重建 BBT 或拒绝挂载。

**追问：坏块表掉电丢失会怎样？**

坏块可能被当 Free 使用，导致写失败/数据丢失；必须多副本/校验，恢复时重建或拒绝挂载。

### 4.5 读恢复如何分级（重读、阈值调整、标坏、搬移）？顺序为什么这样排？预测性失效分析何时触发？

原读→read retry/阈值调整→ECC/软判决→RAID/重读→标坏/搬移；从低成本到高成本；PFA 在 ECC 位数/重试/读计数趋势变差时提前搬移。

1. **原读**：先排除瞬时错误。
2. **read retry/调阈值**：多数阈值漂移/读干扰在这里恢复。
3. **软判决/RAID**：ECC 不可纠时尝试更强解码或条带重建。
4. **重读搬移**：把有效数据搬到新块，避免扩散。
5. **标坏**：确认介质坏，移出 Free，消耗 Spare。

PFA 看 ECC 位数/重试次数/读计数趋势，在 ECC 还能纠的时候就搬移/scrub，避免等到不可纠丢数据。

失败模式：等不可纠才动作，会丢数据/坏块扩散；只测“能读”不算验证读恢复。

**追问：为什么 PFA 要在 ECC 还能纠的时候就搬移？**

等到不可纠就丢数据；趋势上升说明介质退化，提前搬移/退役可以避免未来读失败和坏块扩散。

### 4.6 「块状态 FREE 会说谎」是什么意思？为什么选块必须以数组为准？还有哪些状态字段不可信？

FREE 状态可能过期/乐观（块已占用/标坏但状态未更新）；选块要以数组/BST 实际状态和 valid_count 为准。

状态字段通常是缓存/视图：为了快速选块，代码可能先改状态再改数组，或者反过来；任一处漏更新，就会出现“状态说 FREE、数组说已占用”的分裂。

正确做法是只保留一个权威来源（数组/BST），其他字段由它派生/校验；选块时读权威来源，不用状态字段做代理。唯一闸门 + 账本访问器（C12）能把漏账变成可观测的失败。

失败模式：状态字段说 FREE 但数组已占用，选块会分配一个正在使用的块；如果只报“池满/越界”，说明判据没有区分力。

**追问：为什么“状态字段 + 数组”两套坐标容易出错？**

两套状态各自维护，任一处漏更新就永久漏账；应只保留一个权威来源，其他字段由它派生/校验。

## 第 5 轮：HIL 与主机接口

### 5.1 HIL 做什么、不做什么？为什么请求切分放在 HIL 而不是 FTL？

HIL 把主机协议翻译成内部请求，管队列/门铃/完成、请求拆分、错误映射；FTL 管映射/GC/介质。切分放 HIL 是因为它懂协议传输边界和主机完成语义。

一条 READ 可能跨多个 chunk/LBA，HIL 要把它拆成多个 FTL 子请求，并记录组状态；完成回来时按组聚合，只有全部子请求完成才回 CSW。错误映射也在 HIL：NAND ECC 失败、超时、介质错误都要翻译成 SCSI/NVMe 的 sense。

如果把这套逻辑放 FTL，FTL 就要理解 chunk/LBA 边界、CSW/完成项、sense 映射，协议耦合会扩散到映射/GC 层；HIL 也不再是单一翻译层，换主机接口要同时改 FTL。

失败模式：把请求拆分放 FTL，协议耦合变重；HIL 不做组完成，会出现部分完成/重复 CSW。

**追问：如果把请求拆分放 FTL，会有什么问题？**

FTL 会被迫理解 SCSI（Small Computer System Interface，小型计算机系统接口）/NVMe 的传输边界、完成语义和错误映射，协议耦合变重；HIL 也不再是单一翻译层。

### 5.2 请求对象、组提交、pending 槽、op tag 是什么关系？一条 READ 如何拆成子请求并聚合完成？

请求对象对应一条主机命令；组把子请求聚合；pending 槽/op tag 跟踪在飞子操作；READ 按 chunk/LBA 拆，全部子请求完成才回 CSW。

- 请求对象：保存 LBA、长度、方向、目标槽位；它是主机命令在 HIL 的上下文，后续子请求和完成都从这里取信息。
- 组：记录这条命令还剩多少子请求；任何一个子请求失败，组整体失败；全部完成才允许 HIL 发 CSW，主机只看到一次完成。
- pending 槽 / op tag：每个在飞子操作占一个槽/tag；完成回来时按 tag 找回组，防止完成错配或重复完成；槽也用于超时/拔出时的资源回收。
- READ 拆分：按 chunk/LBA 边界拆成多个 FTL 子请求；每个子请求完成后更新组计数，计数归零才回执；如果中途失败，组进入失败态，不再等待剩余子请求。

**追问：为什么需要组，而不是每个子请求单独回执？**

主机只认一条命令的完成；组把多个子请求聚合为一个主机完成，避免部分完成/重复 CSW，并简化错误归属。

### 5.3 三级完成链是什么？每一级在什么条件下推进？为什么提交与完成必须解耦？

FC 命令完成 → FTL 子操作/组完成 → HIL 主机请求完成；每级有自己的状态/回调；提交与完成解耦才能流水线/异步。

- **FC**：完成 NAND 命令/描述符，写 per-CW 状态；它只报“命令做完了”，不做映射/GC。
- **FTL**：结算子操作/组，更新映射/journal；它把 FC 的 per-CW 状态变成“这个子请求成功/失败”。
- **HIL**：完成主机请求，发 CSW/完成项；它把多个子请求聚合成主机可见的一次完成。

提交与完成解耦才能流水线：主循环发起命令后继续推进其他请求，完成回来再由回调推进下一级。如果提交和完成同步做，主循环会阻塞等 NAND，饿死其他请求/通道。

失败模式：完成错配/double completion；同步等待导致吞吐和尾延迟变差。

**追问：如果提交和完成同步做，会怎样？**

主循环会阻塞等 NAND，饿死其他请求/通道；无法流水线，尾延迟和吞吐都会变差。

### 5.4 易失写缓存（VWC）的语义：早回执、读覆盖、FLUSH 撤销各解决什么？掉电时哪些数据可能丢？FUA 如何处理？

非 FUA（Force Unit Access，强制单元访问）写可早回执，读要能看到缓存数据，FLUSH 建立持久性屏障；掉电可能丢早回执未落盘数据；FUA 要求落介质后回执。

- **早回执**：非 FUA 写进 VWC/写缓冲后就可以回执，主机继续发下一条；失败走 deferred error。
- **读覆盖**：读必须能看到尚未落盘的写数据；如果直接读 NAND，会读到旧数据。
- **FLUSH**：建立持久性屏障，覆盖之前的 VWC 数据；会话结束/异常时撤销 flush job。
- **FUA**：本条写落介质后才回执，粒度比 FLUSH 小。

失败模式：早回执后编程失败不报 deferred error；未 FLUSH 掉电丢数据被当成 bug。

**追问：FUA 和 FLUSH 的区别是什么？**

FUA 是单条写的持久性要求；FLUSH 是批量屏障，覆盖之前的 VWC 数据。两者都建立持久性点，但粒度不同。

### 5.5 USB MSC 的 BOT 为什么只能单命令？这对队列深度和性能意味着什么？接 NVMe 时扩展点在哪？

BOT 是 CBW→data→CSW，同一接口一次一条命令，QD=1；随机 IOPS（Input/Output Operations Per Second，每秒输入输出操作数）受主机命令串行限制，但设备内部可并行；接 NVMe 的扩展点是 HIL 前端。

设备内部仍可拆子请求/多 die 并行，但主机看到的仍然是单命令串行；USB 全速带宽也限制吞吐。接 NVMe 的扩展点在 HIL 前端，不是 FTL/FC。

失败模式：BOT 下用 Q32 测随机性能，测到的是噪声/0，不能代表设备随机性能。

**追问：为什么 BOT 下 CDM（CrystalDiskMark，磁盘性能测试工具）的 Q32T1（Queue depth 32, 1 thread，队列深度 32、1 线程）没有意义？**

BOT 同时只有一条命令在飞，QD 实际上限是 1；Q32 不会产生 32 个并发，测出来接近 0/噪声，不能代表设备随机性能。

### 5.6 两级超时与拔出 / 复位：资源如何回收？为什么需要会话代次？

两级超时是主机命令超时 + 设备内部操作超时；超时后取消/回收槽/buffer/FC 命令；会话代次在 mount/umount/reset 时推进，丢弃旧会话迟到完成。

- **两级超时**：主机命令超时 + 设备内部操作超时；超时后取消/回收槽、buffer、FC 命令，并向上报错。
- **资源回收**：NAND 可能还在跑，不能假设它立即停；拔出/复位可能同时触发多条回收路径，回收要幂等。
- **会话代次**：mount/umount/reset 时推进；完成只认 tag/槽 + 代次，迟到完成按代次丢弃，防止误配给新命令。

**追问：超时后 NAND 还在跑，怎么防 double completion？**

完成只认 tag/槽和会话代次；超时后把槽标记为 stale/回收，迟到完成按代次丢弃，不能再次触发异步完成。

### 5.7 中断与轮询如何取舍？数据面为什么常选轮询？本仓主循环如何推进？

中断低延迟但有开销/上下文；轮询可预测、吞吐高但耗 CPU；数据面常轮询完成队列，控制面可用中断。

中断的问题是每次完成都要进 ISR：保存/恢复上下文、清中断、唤醒主循环；高 IOPS 下中断开销会吃掉 CPU，还可能因为中断风暴导致延迟抖动。

轮询把完成检查放在主循环里：每轮扫 FC/FTL 完成队列，延迟可预测，没有上下文切换；代价是空闲时也占 CPU。本仓单线程 superloop 轮询 FC/FTL，USB 回调异步，属于“数据面轮询、控制面回调”的混合。

选择依据是 I/O 持续性和延迟目标：持续高 IOPS 用轮询，低频控制事件用中断；两者混用时必须统一完成判据，否则会重复完成或漏完成。

**追问：轮询会不会浪费 CPU？**

会，但主控数据面通常有持续 I/O，轮询换低延迟和可预测性；空闲时可降频/中断唤醒。

### 5.8 主机背压「三态返回、不内部排队」的取舍是什么？什么条件下应该排队？

三态返回（接受/忙/错误）把背压交给上层，不无限内部排队；避免延迟膨胀/内存耗尽；只有队列有界、QoS 可保证时才排队。

三态返回的本质是把“设备有没有能力接”告诉上层：接受就继续，忙就让主机重试/排队，错误就上报。这样设备内部不需要无限缓存，内存和延迟都可控。

内部排队看起来吞吐更高，是因为它把等待藏进了设备；主机看到的是更长的 P99，掉电/超时回收时还要处理更多在飞请求。只有队列有界、QoS 可保证、并且能解释最坏延迟时，才应该在内部排队。

BOT 本身 QD=1，天然背压；NVMe 多队列下，背压要落在 HIL 的准入/队列策略上，而不是无限缓存。

**追问：为什么“内部排队”看起来吞吐更高，却可能更糟？**

排队把延迟藏起来，主机看到的是更长的 P99（99th Percentile，99 分位延迟）；无界队列还会吃内存、放大掉电/超时回收成本。吞吐高不等于 QoS 好。

## 第 6 轮：调度与 QoS

### 6.1 主控为什么需要调度？没有调度会出现哪些问题？

调度分配共享资源（通道/die/ECC/CPU/缓冲）给前台读写、GC/WL、元数据；没有调度会饿死读、尾延迟爆炸、GC 风暴、公平性差。

主控没有“空闲 CPU 就多干活”的余量：通道、die、ECC/CPU、buffer 都是共享资源。一个 GC 任务占住 die 或 ECC 引擎，前台读就要排队；后台 checkpoint 占住 FC 命令池，host 写也会被拒绝。

调度的目标不是“公平”，而是保证关键路径的延迟上界：读优先、写批量、后台配额、must-run 只放防死锁任务。如果没有配额，GC 风暴会把读 P99 拉爆；如果没有读优先，写和 GC 会把读饿死。

失败模式：没有调度或后台无配额，GC 风暴会拖垮读延迟；只看吞吐不看尾延迟，会掩盖饿死。

**追问：为什么主控调度比 OS 调度更强调“读优先”？**

读通常是同步/延迟敏感路径，写可以缓冲/后台化；读被饿死会直接表现为主机卡顿，尾延迟最明显。

### 6.2 仲裁算法谱系（FIFO、轮询、加权、截止时间）各自适合什么场景？本仓调度器属于哪一类？

FIFO（First-In First-Out，先进先出）简单无 QoS；轮询公平；加权按权重；截止时间/EDF（Earliest Deadline First，最早截止时间优先）保延迟；本仓是工作项池 + 优先级枚举 + 负载档位/token bucket，读优先、后台配额。

FIFO 简单但没有 QoS，容易 HOL；轮询公平但不区分延迟；WFQ 按权重分配带宽；EDF 保截止时间，适合 QoS。本仓不是完整 WFQ，而是工作项池 + 优先级枚举 + 负载档位/token bucket。

选择仲裁算法要看目标：吞吐优先用 FIFO/轮询，延迟优先用 EDF/优先级，公平优先用 WFQ。单线程/资源有限时，完整 WFQ 的排队/计算开销不划算；确定性优先级 + 配额已经能保证前台保护和可解释性。

失败模式：算法和 QoS 目标不匹配；优先级反转/HOL 没有老化，低优先级请求被饿死。

**追问：为什么本仓不实现完整 WFQ？**

单线程/资源有限，完整 WFQ 的排队/计算开销不划算；用优先级 + token bucket 已能保证前台保护和确定性。

### 6.3 读饥饿为什么重要？本仓靠什么机制避免 GC / 写把读饿死？

GC/写占满通道/CPU，读等不到资源；本仓读优先派发、每 die host 快路径、后台 credit/must-run 限制。

读饥饿的根因是共享资源被后台占满：GC 占住 die/通道，checkpoint 占住 FC 命令池，WL 占住 ECC/CPU，读请求只能排队。表现出来不是平均延迟变高，而是 P99 随时间无界上升。

本仓用三层保护：读优先派发、每 die host 快路径、后台 credit/must-run 限制。判据要看持续写 + GC 下的读 P99/进度，而不是空闲读延迟；如果读延迟随写压力无界上升，说明保护失效。

失败模式：后台配额过大/must-run 滥用，读延迟无界；只测空闲读，测不到饥饿。

**追问：怎么构造一个“读被饿死”的负例？**

持续随机写 + 触发 GC，同时测读 P99；如果读延迟随写压力无界上升，说明读优先/配额失效。

### 6.4 队列深度与并发的区别是什么？队列深度提高后瓶颈会转移到哪里？

QD 是在途请求数；并发是实际可并行资源；QD 超过资源只增加排队延迟，不增加吞吐；瓶颈会转到 NAND/ECC/CPU/主机接口。

QD 增加时，先填满并行资源（多 die/plane、多队列），吞吐上升；资源饱和后，新增请求只能排队，延迟上升、吞吐不变。瓶颈会从主机接口转到 NAND 总线、die busy、ECC/CPU、DMA 或完成路径。

Little's law 描述的是稳态关系：L = λ × W；例 100k IOPS × 100 μs = 10 个在途请求。BOT 的 QD 实际是 1，所以提高 QD 不会带来并发，只会让主机排队。

失败模式：把 QD 当吞吐线性来源；QD 提高后不看瓶颈转移，只看到延迟上升。

**追问：为什么 QD 从 1 加到 32，IOPS 不线性？**

资源并行度有限，超过后请求排队；还有 HOL、GC、ECC 串行化，线性只在资源未饱和时成立。

### 6.5 前台 IO 与后台 GC / WL 协同：配额、must-run、credit 的职责边界是什么？

配额 = token bucket 限后台量；must-run = 不占配额、必须执行的防死锁任务；credit = 预算；前台 host 路径优先；must-run 不能滥用。

配额/token bucket 限制后台每轮工作量；must-run 不占配额、只放防死锁任务（journal/flush/Free 兜底）；credit 是后台任务的预算单位。前台 host 路径优先。

边界是：must-run 必须最小化，否则等于绕过配额；配额要按负载档位调整，不能把后台饿死。监控读 P99、后台进度和通道利用率，判断配额是否合理。

失败模式：must-run 太多，前台读延迟被拖垮；配额太严，GC/checkpoint 进展不足，最终写失败。

**追问：must-run 任务太多会怎样？**

等于后台绕过配额，前台读延迟被拖垮；必须只保留防死锁的最小集合，并有上限/监控。

### 6.6 尾延迟从哪些地方来？如何用设计手段压低尾延迟？

尾延迟来自 GC/后台干扰、L2P miss、NAND retry/ECC、DMA/队列、HOL；用读优先、后台限流、预取、隔离、准入控制压低。

平均值正常但 P99 高，说明有低频但高代价的事件：GC/后台干扰、L2P miss、NAND retry/ECC、DMA/队列或 HOL。

压低尾延迟的手段：读优先、后台限流、预取/顺序检测、隔离、准入控制；还要避免大请求阻塞小请求/HOL。用分段计时和直方图定位，不要只看平均。

失败模式：只看平均值，忽略 GC/miss/retry/HOL；后台限流失效，P99 无界上升。

**追问：平均值正常但 P99 高，说明什么？**

说明有低频但高代价的事件（GC、miss、retry、HOL）；平均值被大量快请求拉低，必须看分布和分段耗时。

## 第 7 轮：端到端可靠性

### 7.1 端到端保护链包含哪些层？每一层防的是「静默数据损坏」还是「可检测错误」？

保护链是主机 E2E（End-to-End，端到端）/PI → HIL CRC/协议校验 → FTL journal/checkpoint/映射校验 → FC CRC/ECC/加扰 → NAND RAID/重试；分别防静默损坏和可检测/可纠错误。

- **E2E/PI**：防主机到设备路径的错位/静默损坏。
- **CRC**：检测数据通路错误和 ECC 误纠。
- **ECC**：纠正 CW 内随机位错。
- **RAID/副本**：恢复整 die/CW 或元数据丢失。

RAID 只在整成员丢失时重建，不能纠正 CW 内位错；E2E 防路径错位，不能替代 NAND ECC。缺一层就有一类失效没有判据：只有 ECC 会误纠，只有 CRC 不能纠错，只有 RAID 处理不了位错。

失败模式：把 RAID 当纠错手段；只做 ECC 不做 CRC/PI，误纠静默通过。

**追问：为什么每一层不能互相替代？**

它们防的失效不同：ECC 纠位错、CRC 检测、RAID 恢复整片、E2E 防路径错位。缺一层就有一类失效没有判据。

### 7.3 什么是静默失效？为什么「跑通、零告警、断言全绿」不能证明功能生效？

静默失效 = 功能没生效但测试全绿；例：CRC 恒过、状态字节丢弃、plane 数组未填、断言恒真；要靠负例注入、计数器、输出对比、上板证据。

跑通只说明路径没崩，不说明功能改变了输出；断言可能在 release 被裁空，或者条件恒真。

证明要靠负例注入、计数器、输出对比和板端证据。FC 层的典型风险是 CRC 恒通过、状态字节丢弃、plane_paa[] 未填；注入 FAIL/FAILC 后若上层仍报成功，说明状态位没有生效。

失败模式：把“跑通/零告警/断言全绿”当验证；只验一条就宣称全验。

**追问：举一个你项目里的静默失效风险，并构造负例。**

FC 层的典型风险是 CRC 恒通过、状态字节丢弃、`plane_paa[]` 未填；注入 FAIL（Operation Fail，上一操作失败）/FAILC 后若上层仍报成功，说明状态位没有生效。负例必须让错误路径真的执行，而不是只看返回值。

### 7.4 掉电保护（PLP）通常怎么做？本仓没有掉电电容时靠什么保证一致性？

PLP 用电容维持掉电后 flush DRAM/缓存；无电容靠写穿/journal/checkpoint/顺序，限制 VWC，接受最后数据丢失但保证一致。

企业级通常有 PLP，消费级常没有；本仓无 PLP，只能承诺 FLUSH 后的持久性，VWC 未 FLUSH 的数据掉电可能丢。

失败模式：假装有 PLP，承诺零丢失；把“允许丢的最后数据”当 bug。

**追问：没有电容怎么向主机承诺持久性？**

只能承诺“FLUSH 成功后已落盘的数据持久”；VWC 下未 FLUSH 的数据掉电可能丢。协议语义要如实，不能假装有 PLP。

### 7.5 错误处理阶梯：可纠错、不可纠错、介质坏、映射坏分别如何降级？主机看到什么？

可纠错→ECC 纠正；不可纠→read retry/RAID/重读搬移；介质坏→标坏/Spare；映射坏→journal/checkpoint/全盘重建；主机看到成功、恢复成功或 MEDIUM ERROR/READ ERROR。

- **可纠错**：ECC 透明纠正，可能记录 ECC 位数；主机看到成功。
- **不可纠错**：read retry/RAID/重读搬移；仍失败则上报，主机看到 MEDIUM ERROR/READ ERROR。
- **介质坏**：标坏/Spare，把有效数据搬走；主机可能看到成功（已恢复）或错误。
- **映射坏**：journal/checkpoint/全盘重建，必要时格式化；主机看到恢复成功或错误。

重试有成本/时限，超过预算或确认介质坏就应上报，避免主机无限等待。

**追问：不可纠错误什么时候应该报给主机，而不是继续重试？**

重试有成本/时限；超过预算或确认介质坏就应上报，避免主机无限等待。错误语义要可解释。

### 7.6 telemetry / SMART 应观测哪些量？如何从 ECC 趋势判断介质退化？

观测 ECC 位数/重试次数、P/E（Program/Erase，编程/擦除）失败、坏块、WAF、GC、温度、队列/延迟、磨损；ECC 位数/重试趋势上升→PFA 提前搬移/scrub。

趋势比单点更重要：同一块 ECC 位数从 0 涨到 3 再涨到 5，比一个静态的 5 更值得搬移。单看平均 ECC 位数不够：平均值掩盖长尾；要看最大值/高分位数/趋势，局部坏块或退化块的 ECC 位数才是有用信号。

失败模式：只看平均，忽略长尾；telemetry 没有趋势，无法触发 PFA。

**追问：为什么单看“平均 ECC 位数”不够？**

平均值掩盖长尾；要看最大值/高分位数/趋势，局部坏块或退化块的 ECC 位数才是有用信号。

## 第 8 轮：取舍复盘与迁移

### 8.1 ADR-1~18 中哪三条最接近行业主流？哪三条是「本仓自拟」或「平台受限」？

较接近主流的是页/CW 级映射、NAND 全表 + SRAM cache、FTL 经 FC 访问 NAND、Super Block、Free Pool/水位、后台配额；较受限的是不实现 RAID、不做 SLC cache、多 LUN 范围有限、软件 FC 构链、单 FTL。

回答时先讲主流，再讲本仓为什么裁剪：软件 FC 是平台没有硬件 FC；单 FTL 是学习平台简化；无 RAID 是功能未验证；无 SLC cache 是本仓用 SLC 器件。不要把本仓现状当行业标准。

失败模式：把所有 ADR 都说成行业标准；把“平台受限”和“设计缺口”混为一谈。

**追问：哪一条 ADR 最像“学习平台妥协”？**

单 FTL + 软件 FC 最像学习平台妥协：主流可能是多核/多实例 + 硬件 FC；本仓用单线程/软件模拟换取可理解性。

### 8.2 软件 FC 与真实硬件 FC 的接口判据是什么？哪些字段必须跨入硬件？

跨入硬件的应是命令语义/描述符字段（PAA、CW 位图、buffer、方向、ECC 模式、状态/ECC 回写），而不是 L2P/GC 策略；硬件只执行，不做映射决策。

接口字段要能自洽校验：META 低位与 PAA 的 plane/cw 必须一致，CW 位图必须和 buffer 长度匹配，方向/ECC 模式要和命令语义一致；这些校验让“字段写错”在 FC 入口就失败，而不是写到错误页。

本仓软件 FC 用 C 复现这些字段；换真实硬件 FC 时，描述符/命令/状态契约不变，软件 ECC/CRC/时序等待可以下放。硬件只执行，不做映射/GC 决策。

失败模式：把 L2P/GC 下放 FC，硬件固化策略；字段不自洽，数据写到错误位置。

**追问：为什么 L2P/GC 不能下放到 FC？**

它们是策略/软件决策，变化频繁；硬件固化会失去灵活性。主流把映射/GC 留在 FTL，FC 只做执行。

### 8.3 本仓与真实主控的差距中，哪些是平台限制，哪些是设计缺口？

平台限制是无 DRAM、无硬件 ECC/FC、单通道、USB 全速/BOT；设计缺口是 RAID 未实现、多 LUN 未充分验证、无 SLC cache、无 NVMe。前者是“做不到”，后者是“没做/没验”。

平台限制是硬件/接口决定的：没有外置 DRAM、没有硬件 ECC/FC、单通道、USB 全速/BOT；换平台才能解。设计缺口是本仓选择/时间/验证不足：RAID 未实现、多 LUN 未充分验证、无 SLC cache、无 NVMe；可以后续补。

短期最影响性能的是 BOT QD=1 和软件 ECC/单线程 CPU；长期是硬件 FC/多通道/DRAM。要按工作负载看瓶颈，不能把“没做”说成“做不到”，也不能用本仓现状推断主流性能。

失败模式：把设计缺口说成平台限制；用本仓现状推断主流性能。

**追问：哪个差距最影响性能？**

短期是 BOT QD=1 和软件 ECC/单线程 CPU；长期是硬件 FC/多通道/DRAM。要按工作负载看瓶颈。

### 8.4 如果换成 NVMe 主机接口，HIL、FTL、FC 各需要改什么？哪些层可以不变？

HIL 换前端（SQ/CQ/doorbell/PRP/SGL、命令解析、完成/错误映射）；FTL 基本不变（队列更深、多 namespace 可选）；FC 不变（同一 NAND）；稳定层是 FTL 映射/GC 和 FC 执行。

- **HIL**：换前端（SQ/CQ/doorbell/PRP/SGL、命令解析、完成/错误映射）；NVMe 的 tag/phase、PRP/SGL 对齐、超时/复位后的迟到完成都要重新验证。
- **FTL**：基本不变（队列更深、多 namespace 可选）；映射/GC/恢复不依赖主机协议。
- **FC**：不变（同一 NAND）；NAND 命令/描述符不变。

**追问：为什么 FTL 可以基本不变？**

FTL 处理的是逻辑请求/映射/介质管理，不依赖主机协议；HIL 把 NVMe 翻译成同样的内部请求即可。

### 8.5 如果换成 TLC 且容量更大，哪些 FTL 设计需要重估？

TLC 需要更强 ECC/LDPC、read retry/软判决、PFA/read scrub、SLC cache、更多 OP、更慢 tPROG、更高 WAF/热；映射/cache 大小、GC/WL 策略要重估。

- **ECC**：BCH t=4 不够，转 LDPC/软判决。
- **读恢复**：更多 retry 档位、PFA/read scrub 更积极，温度/retention 纳入阈值。
- **写路径**：SLC cache、更多 OP、更高 WAF/热；GC/WL 更重。
- **容量**：映射表更大，cache 策略/DRAM/HMB 要重算。

**追问：为什么 TLC 更容易出现读干扰/保持性问题？**

每 cell 级数更多、阈值窗口更窄，同样漂移更容易跨过判定边界；需要更强 ECC/retry/scrub 和温度管理。

### 8.6 如果让你评审一个新主控设计，你会按什么 checklist 提问？

按工作负载/QoS、容量/OP、映射粒度/表位置、GC/WL、掉电恢复、ECC/retry、主机接口/队列、PLP、telemetry、验证/负例、成本/功耗/热来问。

评审先问需求：工作负载是读密集/写密集/混合，延迟/吞吐目标，寿命/成本约束；需求不清，架构选择没有判据。

再问架构：映射粒度/表位置、cache、GC/WL、ECC/RAID、主机接口/队列；然后问可靠性：掉电恢复、读恢复、坏块、PFA；最后问验证：负例、注入、上板证据，以及运行时的 telemetry/功耗/热。

失败模式：只问功能不问 QoS/寿命；只问架构不问验证/负例。

**追问：哪个问题最能暴露设计是否真的想清楚？**

掉电恢复和“判据是否有区分力”。能说清每个掉电窗口 + 负例，通常说明设计和验证都扎实。

### 8.8 用 5 分钟讲清「一条写请求从主机到 NAND 再回来」，列出必经的 10 个关键决策点。

10 个决策点：主机命令解析/拆分、准入/队列、L2P 查找、写缓冲/分配、GC/空间、FC 构链、ECC/CRC/加扰、NAND 编程/状态、完成/错误、映射/journal/checkpoint + HIL 回执。

1. **解析/拆分**：解析 WRITE(10)，按 chunk/LBA 拆子请求，记录 FUA/方向。
2. **准入/队列**：分配槽/组，检查背压；BOT 下 QD=1。
3. **L2P 查找**：查缓存/表，miss 读 NAND region，记录旧映射。
4. **写缓冲/分配**：wbuf 攒页，allocator 选 SB/die/plane。
5. **GC/空间**：检查 Free 水位，必要时触发紧急 GC。
6. **FC 构链**：生成 PAA、CW 位图、buffer、方向/ECC 模式。
7. **ECC/CRC/加扰**：写路径编码，parity 不参与加扰。
8. **NAND 编程/状态**：等 tPROG，检查 FAIL/FAILC；失败则回滚。
9. **完成/错误**：per-CW 状态聚合，失败走 deferred error/sense。
10. **映射/journal/checkpoint + HIL 回执**：program 成功后改 L2P/journal，最后回 CSW。

每个点都要说清失败/掉电会怎样：拆分错会完成错配；准入/队列无界会尾延迟爆炸；L2P 查找 miss 要读 NAND；写缓冲/分配要保证 program-before-map；GC 水位低会前台阻塞；构链错会写错页；ECC/CRC 顺序错会漏检；NAND FAIL/FAILC 要正确处理；完成/错误要能 deferred error；映射/journal 顺序错会丢数据。

**追问：哪两个点最容易混淆、也最值得继续往下追问？**

④/⑤（分配与 GC）和 ⑨/⑩（完成与入账顺序）。它们直接关联 WAF、尾延迟和掉电一致性，容易继续往下钻。

## 附录 A：缩写与术语表

> 正文（不含标题、目录等导航行）只在全文首次出现时展开；之后一律用缩写。本表是完整对照，按领域分组。
> 术语中文以 `docs/glossary.md` 为准；本表与 glossary 冲突时以 glossary 为准并回改本表。
> 本文采用「缩写（English 全称，中文）」的缩写首现格式，与 `docs/guides/doc_authoring.md` §6.1 的「中文（English, 缩写）」顺序不同；原因是本问答以缩写为检索入口。

### A.1 分层、平台与工具

| 缩写 | 英文全称 | 中文 | 备注 |
|---|---|---|---|
| SSD | Solid State Drive | 固态硬盘 | |
| HIL | Host Interface Layer | 主机接口层 | 本仓分层 |
| FTL | Flash Translation Layer | 闪存转换层 | 本仓分层 |
| FC | flash channel controller | 闪存通道控制器 | 本仓分层；不是 Fibre Channel |
| NAND | Not-AND | 与非闪存 | |
| DRAM | Dynamic Random Access Memory | 动态随机存取存储器 | |
| SRAM | Static Random Access Memory | 静态随机存取存储器 | |
| CPU | Central Processing Unit | 中央处理器 | |
| SoC | System on Chip | 片上系统 | |
| OS | Operating System | 操作系统 | |
| RTOS | Real-Time Operating System | 实时操作系统 | |
| ROM | Read-Only Memory | 只读存储器 | |
| HBA | Host Bus Adapter | 主机总线适配器 | |
| DMA | Direct Memory Access | 直接内存访问 | |
| MDMA | Master Direct Memory Access | 主直接内存访问 | STM32 |
| PIO | Programmed I/O | 程序化 I/O | |
| FMC | Flexible Memory Controller | 灵活内存控制器 | STM32 |
| PCC | PC Card | PC 卡时序 | STM32 FMC 的 NAND/PC Card 共用字段 |
| GPIO | General-Purpose Input/Output | 通用输入输出 | |
| AXI | Advanced eXtensible Interface | 高级可扩展接口 | ARM |
| D-Cache | Data Cache | 数据缓存 | |
| UOP | micro-operation | 微操作 | 本仓 NAND 微码步骤 |
| SWD | Serial Wire Debug | 串行线调试 | |
| ADR | Architecture Decision Record | 架构决策记录 | |
| UT | Unit Test | 单元测试 | |
| CDM | CrystalDiskMark | — | 磁盘性能测试工具 |
| H2testw | — | — | U 盘容量/完整性测试工具 |

### A.2 NAND、介质与可靠性

| 缩写 | 英文全称 | 中文 | 备注 |
|---|---|---|---|
| ONFI | Open NAND Flash Interface | 开放 NAND 接口 | |
| SLC | Single-Level Cell | 单层单元 | 1 bit/cell |
| MLC | Multi-Level Cell | 多层单元 | 2 bit/cell |
| TLC | Triple-Level Cell | 三层单元 | 3 bit/cell |
| QLC | Quad-Level Cell | 四层单元 | 4 bit/cell |
| LSB | Least Significant Bit | 最低有效位 | TLC 下页 |
| CSB | Central Significant Bit | 中间有效位 | TLC 中间页；部分资料写 Center |
| MSB | Most Significant Bit | 最高有效位 | TLC 上页 |
| CE | Chip Enable | 片选 | |
| LUN | Logical Unit | 逻辑单元 | |
| CW | Codeword | 码字 | 本仓 528 B |
| META | Metadata | 元数据 | 本仓每 CW 前 4 B |
| USER | User Data | 用户数据区 | 本仓每 CW 512 B |
| OOB | Out-of-Band | 带外区 | 备用区 |
| R/B# | Ready/Busy# | 就绪/忙信号 | |
| CLE | Command Latch Enable | 命令锁存使能 | |
| ALE | Address Latch Enable | 地址锁存使能 | |
| RE# | Read Enable# | 读使能 | |
| WP# | Write Protect# | 写保护 | |
| RDY | Ready | 器件就绪 | 状态位 bit6 |
| ARDY | Array Ready | 阵列就绪 | 状态位 bit5 |
| FAIL | Operation Fail | 上一操作失败 | 状态位 bit0 |
| FAILC | Cache Program Failure (N−1) | 上一页缓存编程失败 | 状态位 bit1 |
| ISPP | Incremental Step Pulse Programming | 增量步进脉冲编程 | |
| P/E | Program/Erase | 编程/擦除 | |
| RBER | Raw Bit Error Rate | 原始误码率 | |
| UBER | Uncorrectable Bit Error Rate | 不可纠误码率 | |
| ECC | Error Correction Code | 纠错码 | |
| BCH | Bose–Chaudhuri–Hocquenghem | BCH 码 | |
| LDPC | Low-Density Parity-Check | 低密度奇偶校验码 | |
| CRC | Cyclic Redundancy Check | 循环冗余校验 | |
| RAID | Redundant Array of Independent Disks | 独立磁盘冗余阵列 | |
| JEDEC | Joint Electron Device Engineering Council | 固态技术协会 | 标准组织 |
| XOR | Exclusive OR | 异或 | RAID/校验 |
| NV-DDR | NAND DDR | NAND 同步 DDR 接口 | |
| NV-LPDDR | NAND Low-Power DDR | NAND 同步低功耗 DDR 接口 | |
| PFA | Predictive Failure Analysis | 预测性失效分析 | |
| BBT | Bad Block Table | 坏块表 | |
| BST | Block State Table | 块状态表 | |
| SB | Super Block | 超级块 | |
| gblock | global block number | 全局块号 | 非缩写 |
| region | — | 映射区间 | 本仓 1 region = 512 LBA |
| spare area | — | 备用区 | |

### A.3 地址、映射与一致性

| 缩写 | 英文全称 | 中文 | 备注 |
|---|---|---|---|
| LBA | Logical Block Address | 逻辑块地址 | |
| PBA | Physical Block Address | 物理块地址 | 系统物理地址 |
| PAA | Physical Array Address | 物理阵列地址 | 芯片内地址 |
| L2P | Logical-to-Physical | 逻辑到物理映射 | |
| P2L | Physical-to-Logical | 物理到逻辑映射 | |
| IU | Indirection Unit | 映射单元 | 本仓 IU = 1 CW = 512 B |
| GC | Garbage Collection | 垃圾回收 | |
| WL | Wear Leveling | 磨损均衡 | 不是 wordline |
| WAF | Write Amplification Factor | 写放大因子 | |
| OP | Over-Provisioning | 预留空间 | FTL/容量语境 |
| OP | Operation | 操作码 | FC/ONFI 语境 |
| CP | Checkpoint | 检查点 | |
| WAL | Write-Ahead Log | 预写日志 | |
| VWC | Volatile Write Cache | 易失写缓存 | |
| HMB | Host Memory Buffer | 主机内存缓冲 | |
| wbuf | write buffer | 写缓冲 | |
| mem2mem | memory-to-memory | 存储器到存储器 | |

### A.4 主机接口与协议

| 缩写 | 英文全称 | 中文 | 备注 |
|---|---|---|---|
| SCSI | Small Computer System Interface | 小型计算机系统接口 | |
| SATA | Serial ATA | 串行 ATA | |
| ATA | AT Attachment | AT 附件 | |
| AHCI | Advanced Host Controller Interface | 高级主机控制器接口 | |
| FIS | Frame Information Structure | 帧信息结构 | |
| CFIS | Command FIS | 命令帧信息结构 | |
| ACMD | ATAPI Command | ATAPI 命令 | |
| ATAPI | AT Attachment Packet Interface | AT 附件包接口 | |
| PRDT | Physical Region Descriptor Table | 物理区域描述符表 | |
| NCQ | Native Command Queuing | 原生命令队列 | |
| PxCI | Port x Command Issue | 端口 x 命令发出寄存器 | |
| eMMC | embedded MultiMediaCard | 嵌入式多媒体卡 | |
| CMDQ | Command Queue | 命令队列 | |
| UFS | Universal Flash Storage | 通用闪存存储 | |
| MCQ | Multi-Circular Queue | 多循环队列 | UFS 4.x |
| UPIU | UFS Protocol Information Unit | UFS 协议信息单元 | |
| USB | Universal Serial Bus | 通用串行总线 | |
| MSC | Mass Storage Class | 大容量存储类 | |
| BOT | Bulk-Only Transport | 仅批量传输 | |
| UAS | USB Attached SCSI | USB 附加 SCSI | |
| UASP | USB Attached SCSI Protocol | USB 附加 SCSI 协议 | |
| CBW | Command Block Wrapper | 命令块封装 | |
| CSW | Command Status Wrapper | 命令状态封装 | |
| ASC | Additional Sense Code | 附加感知码 | |
| ASCQ | Additional Sense Code Qualifier | 附加感知码限定符 | |
| NVMe | NVM Express | 非易失性内存主机控制器接口规范 | |
| NVMe-oF | NVMe over Fabrics | 基于 Fabrics 的 NVMe | |
| SQ | Submission Queue | 提交队列 | |
| CQ | Completion Queue | 完成队列 | |
| QD | Queue Depth | 队列深度 | |
| PRP | Physical Region Page | 物理区域页 | |
| SGL | Scatter-Gather List | 分散聚集列表 | |
| MSI-X | Message Signaled Interrupts Extended | 扩展消息信号中断 | |
| MMIO | Memory-Mapped I/O | 内存映射 I/O | |
| PCIe | Peripheral Component Interconnect Express | 高速外围组件互连 | |
| SR-IOV | Single Root I/O Virtualization | 单根 I/O 虚拟化 | |
| CMB | Controller Memory Buffer | 控制器内存缓冲 | |
| ZNS | Zoned Namespace | 分区命名空间 | |
| FDP | Flexible Data Placement | 灵活数据放置 | |
| OCSSD | Open-Channel SSD | 开放通道 SSD | |
| KV | Key-Value | 键值 | |
| PLP | Power Loss Protection | 掉电保护 | |
| FUA | Force Unit Access | 强制单元访问 | |
| DSM | Data Set Management | 数据集管理 | |
| DLFEAT | Deallocate Logical Block Features | 解除分配逻辑块特性 | NVMe Identify 字段 |
| PI | Protection Information | 保护信息 | |
| DIF | Data Integrity Field | 数据完整性字段 | |
| T10 | INCITS T10 | SCSI 标准委员会 | |
| SBC | SCSI Block Commands | SCSI 块命令 | |
| SMART | Self-Monitoring, Analysis and Reporting Technology | 自监测、分析与报告技术 | |
| TCG | Trusted Computing Group | 可信计算组织 | |
| E2E | End-to-End | 端到端 | |

### A.5 调度、性能与调试

| 缩写 | 英文全称 | 中文 | 备注 |
|---|---|---|---|
| QoS | Quality of Service | 服务质量 | |
| IOPS | Input/Output Operations Per Second | 每秒输入输出操作数 | |
| HOL | Head-of-Line | 队头阻塞 | |
| FIFO | First-In First-Out | 先进先出 | |
| RR | Round Robin | 轮询 | |
| WFQ | Weighted Fair Queuing | 加权公平队列 | |
| EDF | Earliest Deadline First | 最早截止时间优先 | |
| LRU | Least Recently Used | 最近最少使用 | |
| P99 | 99th Percentile | 99 分位延迟 | |
| Q1T1 / Q32T1 | Queue depth 1/32, 1 thread | 队列深度 1/32、1 线程 | CrystalDiskMark 记法 |
| RND4K | Random 4K | 随机 4K | CrystalDiskMark 测试名 |
| CFSR | Configurable Fault Status Register | 可配置故障状态寄存器 | Cortex-M7 |
| HFSR | HardFault Status Register | 硬故障状态寄存器 | Cortex-M7 |
| MMFAR | MemManage Fault Address Register | 内存管理故障地址寄存器 | Cortex-M7 |
| BFAR | BusFault Address Register | 总线故障地址寄存器 | Cortex-M7 |
| PC | Program Counter | 程序计数器 | |
| LR | Link Register | 链接寄存器 | |
| EXC_RETURN | Exception Return | 异常返回码 | |

### A.6 裸英文术语

| 术语 | 中文 | 备注 |
|---|---|---|
| journal | 日志 | L2P 增量日志 |
| checkpoint | 检查点 | 映射表与状态的周期落盘 |
| victim | 回收牺牲块 | GC 选中的搬移源块 |
| die | 裸片 | |
| plane | 平面 | |
| channel | 通道 | |
| block | 块 | |
| page | 页 | |
| descriptor | 描述符 | |
| doorbell | 门铃 | |
| write-back | 写回 | |
| flush | 缓存同步 | |
| program-before-map | 先编程后映射 | |
| deferred write completion | 待入账 | |
| read disturb | 读干扰 | |
| read recovery | 读恢复 | |

### A.7 编号与记号

| 记号 | 含义 | 备注 |
|---|---|---|
| ADR-1~18 | 架构决策记录编号 | ADR 全称见 A.1 |
| C7 / C9 / C12 / H29 / P11 / R12 | 规则编号 | 见 `CLAUDE.md` / `.claude/rules/c-coding.md` |
| BA6 | block address bit 6 | 本器件块地址位 |
| tR / tPROG / tBERS | 读 / 编程 / 擦除时间 | 时序符号 |
| tRC / tREA / tWP | 读周期 / RE# 访问 / WE# 脉冲宽度 | 时序符号 |
| GT/s / MT/s | gigatransfers / megatransfers per second | 每秒千兆 / 兆次传输 | 接口速率 |
| 1 MiB / 1 GiB | 2^20 B / 2^30 B | 与十进制 MB/GB 区分 |
