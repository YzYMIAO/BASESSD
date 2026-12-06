# FTL 设计（DRAM-less）

> 本文描述 BASESSD 的闪存转换层（Flash Translation Layer, FTL）**当前设计**：它要解决的问题、
> 模块边界、数据结构、状态流转与掉电语义。与 [`fc_nand_design.md`](fc_nand_design.md)
> （FC + NAND 底层）平行，共同构成 SSD 固件设计。
>
> 本文**只描述当前设计**。变更史与逐版本决策见 `docs/README.md` 的文档地图；正文不承载变更叙事。

---

## 目录

- [0. 摘要](#s0)
  - [0.1 问题与约束](#s0-1)
  - [0.2 方案要点](#s0-2)
  - [0.3 范围与非目标](#s0-3)
  - [0.4 文档约定](#s0-4)
- [1. 需求、约束与总体设计](#s1)
  - [1.1 为什么需要 FTL](#s1-1)
  - [1.2 为什么是 DRAM-less](#s1-2)
  - [1.3 设计目标与导出约束](#s1-3)
  - [1.4 模块全景与主流程图](#s1-4)
  - [1.5 重要数据/状态流转路径](#s1-5)
  - [1.6 DRAM 型 vs DRAM-less / 企业级 vs 消费级](#s1-6)
- [2. 介质与地址模型](#s2)
  - [2.1 NAND 几何与容量预算](#s2-1)
  - [2.2 LBA / region / PBA / PAA / META](#s2-2)
  - [2.3 固定元数据区布局](#s2-3)
  - [2.4 单一坐标与转换漏斗](#s2-4)
  - [2.5 介质布局版本与自动格式化](#s2-5)
- [3. 模块设计](#s3)
  - [3.1 Host 提交 / group / pending](#s3-1)
  - [3.2 完成派发面](#s3-2)
  - [3.3 页打包写缓冲](#s3-3)
  - [3.4 FTL service 与请求调度](#s3-4)
  - [3.5 L2P Cache](#s3-5)
  - [3.6 元数据目录](#s3-6)
  - [3.7 Journal](#s3-7)
  - [3.8 Checkpoint](#s3-8)
  - [3.9 分配器 / BST / Super Block](#s3-9)
  - [3.10 坏块表](#s3-10)
  - [3.11 磨损计数持久化与静态磨损均衡](#s3-11)
  - [3.12 GC 策略与迁移引擎](#s3-12)
  - [3.13 读恢复](#s3-13)
  - [3.14 引导与掉电恢复](#s3-14)
  - [3.15 FTL↔FC 接口](#s3-15)
  - [3.16 cache 序列（cache read / cache program）](#s3-16)
- [4. 端到端场景](#s4)
  - [4.1 首次上电 / 介质版本不匹配 → 格式化](#s4-1)
  - [4.2 干净启动（clean start）](#s4-2)
  - [4.3 掉电恢复（power-failure start）](#s4-3)
  - [4.4 主机读](#s4-4)
  - [4.5 主机写](#s4-5)
  - [4.6 L2P 脏 region 回写与 Directory commit](#s4-6)
  - [4.7 Checkpoint](#s4-7)
  - [4.8 GC / WL / 预测性迁移](#s4-8)
  - [4.9 后台调度一轮](#s4-9)
  - [4.10 大范围读写命令的拆分与物理落点](#s4-10)
- [5. 数据与状态模型](#s5)
  - [5.1 结构体关系](#s5-1)
  - [5.1.1 模块 handle 契约](#s5-1-1)
  - [5.1.2 字段所有权与单写者](#s5-1-2)
  - [5.2 状态机总表](#s5-2)
  - [5.3 持久化对象与恢复来源](#s5-3)
  - [5.4 单 FTL 与全局坐标](#s5-4)
  - [5.5 不变量清单](#s5-5)
- [6. 已知限制与待办](#s6)
  - [6.1 未验证状态](#s6-1)
  - [6.2 已知限制](#s6-2)
  - [6.3 后续阶段](#s6-3)
  - [6.4 明确不实现](#s6-4)
- [7. 附录](#s7)
  - [7.A 常量/阈值总表](#s7-a)
  - [7.B 当前结构索引](#s7-b)
  - [7.C 静默失效与证据判据清单](#s7-c)
  - [7.D 术语速查](#s7-d)

<a id="s0" name="s0"></a>

## 0. 摘要

<a id="s0-1" name="s0-1"></a>

### 0.1 问题与约束

FTL 把主机的逻辑块地址（LBA）覆盖写映射到 NAND 的追加写。目标器件是单裸片（die）SLC NAND
（2 平面（plane）× 2048 块（block）× 64 页（page）× 4 CW，1 CW = 512 B 用户数据），主机可见容量
424 MiB；无外置 DRAM，L2P 全表必须留在 NAND，片上 SRAM 只放小型映射区间缓存（region cache）。

约束来自三端：

- **NAND**：按页编程、按块擦除；同一页不能二次编程；
- **主机**：按 512 B LBA 覆盖写，要求完成语义与掉电一致性；
- **平台**：无外置 DRAM，SRAM 不足以常驻映射表。

因此 FTL 必须同时解决：地址映射、写放大、垃圾回收、磨损均衡、坏块隔离、掉电恢复。

<a id="s0-2" name="s0-2"></a>

### 0.2 方案要点

| 编号 | 要点 | 设计选择 |
|---|---|---|
| P1 | 映射 | IU = 1 CW；L2P 全表 4 MiB 存 NAND，SRAM 只缓存 64 个 region |
| P2 | 写路径 | 写缓冲（write buffer, wbuf）攒页 → 先编程后映射 → L2P 写回（write-back） → 日志（Journal）WAL |
| P3 | 元数据 | 固定分区 + Directory + 目录检查点 + 检查点（Checkpoint）+ Journal 截断 |
| P4 | 空间与可靠性 | 超级块（super block）、块池账本（block pool ledgers）、GC / 静态 WL / 预测退役、BBT / Spare、读恢复 |
| P5 | 执行 | HIL → group / pending → 完成派发；单线程 superloop + 每轮调度 |
| P6 | 一致性 | Journal 先于映射、F10 屏障、早回执 + deferred error |

| 要点 | 主要章节 |
|---|---|
| P1 | §2、§3.6、§3.5 |
| P2 | §3.5、§3.7、§3.1~§3.3 |
| P3 | §3.14、§3.6、§3.7、§3.8 |
| P4 | §3.9~§3.11、§3.12、§3.13 |
| P5 | §3.1~§3.4、§3.15、§3.16 |
| P6 | §3.7、§3.12、§4.3、§4.5、§4.6 |

逐模块的对应关系见 §3 开头的模块地图；各章开头另有「支撑摘要」标注。

<a id="s0-3" name="s0-3"></a>

### 0.3 范围与非目标

本文描述 FTL 的当前设计：需求背景、模块边界、数据结构、状态流转、失败语义与不变量。

不描述：

- FC / NAND 内部实现（命令链、ECC / CRC、时序）→ `fc_nand_design.md`；
- 对外接口的逐字段契约 → 公共 FTL 接口头（签名以头文件为准）；
- 逐版本决策史与上板记录 → revision history 与验证文档；
- 未实现 / 未验证项的当前状态 → §6。

<a id="s0-4" name="s0-4"></a>

### 0.4 文档约定

- **主流 / 本仓自定**：写「主流」必须给出出处（`controller_target_features.md` §8 的 ADR）；说不出出处标「本仓自定」，
  不得写成行业标准。
- **代码为准**：常量与签名以代码 / 头文件为唯一权威；本文只给名称、值与设计含义。
- **章节引用**：本文 `§x.y` 均指向本文自身；跨文档引用写全文件名。
- **图与表**：图只表达结构与顺序，不替代不变量；表中的值必须能从代码推导。
- **术语**：术语速查见 §7.D。

---

<a id="s1" name="s1"></a>

## 1. 需求、约束与总体设计

> 支撑摘要：P1~P6 的问题、约束与总体方案。

<a id="s1-1" name="s1-1"></a>

### 1.1 为什么需要 FTL

NAND 有四个物理事实，主机语义（按 LBA 覆盖写）与它们直接冲突：

| NAND 事实 | 对主机的后果 | FTL 的职责 |
|---|---|---|
| **擦后写**：编程只能 1→0，改写必须先擦整块 | 不能原地覆盖 512 B | 写新位置 + 更新 L2P（异地更新） |
| **擦除单位远大于写单位**：块 64 页，页 4 CW | 改 1 个 CW 也要占新页 | 页打包写缓冲、CW 级映射、GC |
| **块会坏**：出厂坏块 + 运行时坏块 | 坏块上的数据不可恢复 | BBT 扫描/隔离/替换（Spare） |
| **磨损与读干扰**：P/E 有限，反复读会扰动邻近单元 | 写集中会提前耗尽某些块 | 动态/静态 WL、读干扰（read disturb）计数、读恢复 |

FTL 因此承担四件事：**地址映射**（L2P）、**空间管理**（Allocator / GC / WL）、
**掉电一致性**（Journal / Checkpoint）、**介质健康**（BBT / 读恢复（read recovery））。
FTL 不直接碰 NAND，一律经 FC 接口下发命令，由 FC 保证 CRC + ECC + 加扰的数据保护链。

<a id="s1-2" name="s1-2"></a>

### 1.2 为什么是 DRAM-less

本仓没有外置 DRAM，片上 SRAM 也装不下 4 MiB 的 L2P 全表：

| 量 | 值 |
|---|---|
| 用户容量 | **424 MiB = 868,352 个 IU（512 B）**；物理映射空间 1,048,576 IU（含固定元数据/L2P 日志区/OP/Spare） |
| L2P 每条 entry | 4 B（`DWORD`） |
| L2P 全表 | 4 MiB |
| SRAM region cache | 映射数据 64 行 × 2 KiB ≈ 128 KiB；行状态另计 |
| 覆盖的工作集 | 64 × 512 = 32,768 个 LBA = 16 MiB LBA 空间 |

⇒ **L2P 全表存 NAND，SRAM 只缓存最近访问的 region**。读 miss 时按需加载；
写命中时只改 RAM（write-back (写回)），脏行由 Journal 保掉电一致性。

这与 UFS/eMMC 等无 DRAM（DRAM-less）主控同构：表在 NAND、SRAM 做 cache、用日志/快照恢复。
**不是**把表放 SDRAM 的“伪 DRAM-less”，也不是有 DRAM 的企业级形态（见 §1.6）。

<a id="s1-3" name="s1-3"></a>

### 1.3 设计目标与导出约束

| 目标 | 导出约束 | 落点 |
|---|---|---|
| 主机写不丢映射 | 映射变更先入 Journal；Checkpoint 截断前 Journal 不得擦 | §3.7、§3.8 |
| 掉电恢复时间有界 | Journal 容量有界 + 定期 Checkpoint；块元数据快照避免全元数据重建（full metadata rebuild） | §3.8、§3.14 |
| 前台不会被后台饿死 | 单线程 superloop；后台按负载分档 + token bucket 配额；强制任务（mandatory task）只放防死锁动作 | §3.4 |
| 写放大可控 | CW 级映射 + 页打包 + 只搬有效 CW + 冷热分离 | §3.3、§3.12 |
| 容量不无声流失 | 池账本唯一闸门；坏块/退役块不得留在空闲池（Free Pool）；块元数据快照 | §3.9、§3.8 |
| 坏块不扩散 | 出厂扫描先读后擦；运行时隔离 + Spare 按 plane 补充 | §3.10 |
| 读失败可恢复 | CRC 重读一次 → 标坏搬移；ECC 趋势预测 | §3.13 |

**不可协商的约束**：

- FTL 只经 FC 访问 NAND，不直接操作 NAND 寄存器/引擎（§3.15）。
- `CONFIG_FC_RAID` 保持 0；当前不实现 RAID（§6.4）。
- 单线程 superloop + ISR，无 RTOS；所有异步性由状态机 + 完成回调表达。
- 介质格式由 `FTL_MEDIA_LAYOUT_VERSION` 标记；版本不符时首启自动格式化（§2.5）。

<a id="s1-4" name="s1-4"></a>

### 1.4 模块全景与主流程图

下图是**覆盖全部 FTL 模块与真实场景**的总图：上电恢复、主机读、主机写、
元数据落盘、后台回收都画在一起。节点方括号里的 `S3-x` / `S4-x` 是对应章节。

```mermaid
flowchart TB
 subgraph "主机与请求"
  H1["Host USB MSC / UART CLI"] --> H2["ssd_controller_submit 一次受理整条 host 请求（设备级 FTL 组）"]
  H2 --> H3["host 读 / 写入口 S3-9"]
  H3 --> H4["完成组 group next outstanding"]
  H4 --> H5["host_group_subop_issue S3-9"]
 end

 subgraph "数据面"
  H5 --> D1{"读还是写"}
  D1 -- "读" --> R1["wbuf 命中 S3-11"]
  R1 -- "是" --> R2["同步拷出"]
  R1 -- "否" --> R3["l2p_read S3-6"]
  R3 -- "hit" --> R4["得到 PBA"]
  R3 -- "miss LOADING" --> R5["起 region load FTL_AGAIN,下轮重试"]
  R3 -- "未映射" --> R6["零填充"]
  D1 -- "写" --> W1["wb_append S3-11"]
  W1 --> W2["wb_flush 成对分配 S3-2"]
 end

 subgraph "命令与完成"
  R4 --> C1["提交命令 S3-10"]
  W2 --> C1
  C1 --> C2["FC descriptor chain S3-15"]
  C2 --> C3["NAND 执行"]
  C3 --> C4["FC CQ"]
  C4 --> C5["ftl_service_pump ftl_op_drain S3-10"]
  C5 --> C6["drain 循环体：按 request.op 选服务函数"]
  C6 --> C7["ftl_host_io_op_callback 读拷回写 confirm"]
 end

 subgraph "元数据与一致性"
  C7 --> M1["ftl_confirm_write 先 ready,再应用 S3-6"]
  M1 --> M2["jrn_append S3-7"]
  M1 --> M3["l2p_write CLEAN 到 DIRTY S3-6"]
  M1 --> M4["BST valid_count 加一或减一 S3-2"]
  M3 --> M5["l2p_flush_kick DIRTY 到 FLUSHING"]
  M5 --> M6["md_slot_pair_append S3-5"]
  M6 --> M7["写主副本页再到备副本页"]
  M7 --> M8["md_commit_region(MD_COMMIT_PAIR) S3-5"]
  M2 --> M9["jrn_watermark_update 85 百分比 95 百分比 S3-7"]
  M9 --> M10["cp_job_begin S3-8"]
  M10 --> M11["flush regions 到目录检查点到块元数据快照到磨损快照到 Header 到截断 Journal"]
 end

 subgraph "后台与空间"
  M11 --> B1["ftl_sched 后台策略 强制任务 / 配额任务 S3-12"]
  B1 --> B2["GC 求值 S3-13"]
  B1 --> B3["静态 WL S3-4"]
  B1 --> B4["md_handle S3-5"]
  B1 --> B5["Journal BBT CP 持久化 S3-3 S3-4 S3-7 S3-8"]
  B2 --> B6["migrate job READ 到 WRITE 到 FLUSH_JRN 到 ERASE"]
  B3 --> B6
  B6 --> B7["allocator 归还退役 S3-2"]
  B1 --> B8["rr_handle S3-14"]
  B8 --> B9["CRC 重读标坏"]
 end

 subgraph "上电与恢复"
  P1["实例初始化 S3-1"] --> P2["介质版本检查 S2-5"]
  P2 --> P3["jrn_page_scan_latest cp_pool_find_latest S3-7 S3-8"]
  P3 --> P4{"fresh clean PF"}
  P4 --> P5["块元数据快照恢复 journal replay full metadata rebuild S4-1 至 S4-3"]
  P5 --> P6["carve build pools 到 Ready"]
 end

 P6 -.->|启动完成| H1
 C7 -.->|完成后| B1
```

读图要点：

- **实线**是数据/控制流；**虚线**是阶段切换（启动完成、一次 IO 完成后进入后台）。
- 主机写路径在 `C7` 之后**只改 RAM 元数据**（Journal + L2P cache + BST）；
 真正的 NAND 元数据写发生在后台（`M5` 起）或 Checkpoint（`M10`）。
- 所有 NAND 命令最终都走 `C1→C2→C3→C4→C5→C6`：**提交与完成解耦**，
 完成由完成标签（completion tag）选择服务函数（§3.2）。
- 上电路径 `P1→P6` 在进入 superloop 之前完成；`P5` 的 full metadata rebuild 是兜底，优先走快照/回放。

<a id="s1-5" name="s1-5"></a>

### 1.5 重要数据/状态流转路径

| 路径 | 入口 | 经过模块 | 持久状态变化 | 失败分支 | 场景 |
|---|---|---|---|---|---|
| **P1** 读命中 | host 读入口 | §3.1 → §3.3（wbuf）或 §3.5（cache）→ §3.2 → §3.15 | 无持久变化（读计数随下一次 CP 的磨损快照落盘） | ECC 失败 → §3.13 | §4.4 |
| **P2** 读 miss | 同上 | §3.5 region load → 下轮重试 | 无（cache 行 CLEAN） | load 失败 → 行 INVALID，重试 | §4.4 |
| **P3** 主机写 | host 写入口 | §3.3 wbuf → §3.9 分配 → §3.2 → §3.15 → 完成 §3.5/§3.7/§3.9 | Journal 追加；L2P 行 DIRTY；BST valid ±1 | 编程失败 → 关 SB + 标坏，L2P 不动 | §4.5 |
| **P4** 脏 region 回写 | 缓存驱逐 / 后台缓存同步（flush） / CP | §3.5 → §3.6 append → 写页 → commit | L2P region 新位置；Directory 更新；live 位图 增减 | 写失败 → 行回 DIRTY，Directory 不登记 | §4.6 |
| **P5** Checkpoint | 水位/写入量/定时/紧急 | §3.8：快照 → flush regions → 目录检查点 → 块元数据 → 磨损 → Header → 截断 | 新 CP record；目录检查点；Journal 水位标志/预擦 | flush 失败 → 中止，不写 Header | §4.7 |
| **P6** GC / WL / 预测迁移 | 后台触发 / 写路径紧急 GC | §3.12：选 victim → 读 → 反查有效 → 写新页 → 改 L2P/Journal → 屏障 → 擦 | 新位置映射；journal 条目；源块擦除/归还或退役 | 分配不到目标页 → 中止且不擦 victim | §4.8 |
| **P7** 读恢复 | host 读 ECC 失败 | §3.13：托管 pending → 单次读 + CRC 重读 → 标坏/搬移 | 成功则拷回；失败则 BBT 标坏 + 迁移 | 提交侧长期无进展 → 按失败收尾 | §4.9 |
| **P8** 上电恢复 | 后端初始化后 | §3.14 → §2.5 版本 → 全 die scan → barrier 共识 → 全 die load → §3.14 三分支 → full metadata rebuild | 块元数据/映射/cache 从介质重建 | 快照/探测不一致 → full metadata rebuild 兜底 | §4.1~4.3 |

<a id="s1-6" name="s1-6"></a>

### 1.6 DRAM 型 vs DRAM-less / 企业级 vs 消费级

| 维度 | 本仓（DRAM-less） | 消费级 DRAM-less（UFS/eMMC 类） | 企业级（有 DRAM） |
|---|---|---|---|
| L2P 表位置 | NAND | NAND | DRAM 全表 |
| SRAM 角色 | 64 region 的 cache | 32~256 region cache | 表常驻，cache 不是瓶颈 |
| 替换策略 | CLOCK | CLOCK / 2Q | 不需要 |
| 写策略 | write-back (写回) + Journal | write-back (写回) + Journal | 直写 DRAM |
| 映射粒度 | CW（512 B） | 4 KiB（通常） | 4 KiB |
| 元数据位置 | 固定池 + 固定预留 L2P 日志区 | 固定池 + 动态 | 跨 Die 动态 + RAID1 |
| OP | 10% | 7~15% | 7~28% |
| 掉电 | 无电容，软件恢复 | 通常无电容 | 电容/PLP |

**本仓对齐的是 DRAM-less 这一支**。引用“主流”时指 DRAM-less 主控的形态
（DFTL / UFS / eMMC / 开源 DRAM-less FTL），不是有 DRAM 的企业级形态。
两边共有的概念（页级映射、GC、WL、Journal）可以对照；但“表常驻 DRAM”“硬件 PLP”
这类前提在本仓不成立，不能照搬。

---

<a id="s2" name="s2"></a>

## 2. 介质与地址模型

> 支撑摘要：P1 映射（地址与介质基础）。

<a id="s2-1" name="s2-1"></a>

### 2.1 NAND 几何与容量预算

| 参数 | 值 |
|---|---|
| 目标器件 | MT29F4G08（SLC），4 Gb，x8，ONFI 1.0 |
| Page main / spare | 2048 B / 64 B |
| CW 布局 | `[META:4][CRC:4][USER:512][PARITY:8]` = 528 B |
| CW / Page | 4（每页映射单元数） |
| Page / Block | 64 |
| Block / Plane | 2048 |
| Plane / LUN | 2 |
| 每 LUN 块数 | 4096（2 plane × 2048） |
| 用户容量（主机可见） | 424 MiB（数据块 3392 × 64 页 × 4 CW × 512 B） |
| 拓扑维度 | `CH_NUM × CE_NUM × LUN_NUM`（静态上限；运行时以扫描结果为准） |

**设备模型**：设备级状态结构（`ftl_dev_s`）只放**跨 die 共享的那一份**：pending / group 表、
flags、统计、cache 流检测、`l2p_flush_due`、CP barrier / epoch。L2P 是**全局映射区间（region）命名空间 + 每 die L2P 缓存（L2P cache）**（每 die 一份；region 的归属 die 决定
映射页 / Journal / CP 落在哪个后端）；Directory / Journal / CP / allocator / wbuf / GC
也按 die 各一份（每 die 后端上下文数组）。请求调度器是**设备一份** `ftl_sched_s`（全局 item
池 / credit / 负载档位，按 die 预留后台执行槽）。主机 LBA 的**写策略**按 page 条带（连续
8 LBA 为一个 pair 页，下一页轮转到下一个 die）选择首选 data die；**data die 的最终
真值在 L2P 条目的物理块地址（PBA）里**，挂载后的读 / GC 不再按 LBA 反推。静态数组维度用
`FTL_DIE_MAX`，运行时实际 die 数用 `DIE_MAX`。

> **术语**：本仓是 **single FTL**（single FTL / device-level FTL）：一份全局映射
> 命名空间与设备级控制状态管理所有 LUN；每个 die 只保留执行后端与归属 die 侧元数据。
> 这与「每 LUN 一份独立 FTL 实例（multiple FTL instances）」不同：后者各自拥有映射，
> 需 HIL 拆请求并聚合完成。

**运行时拓扑**：主控不假设矩形满配。上电扫描 `(ch,ce)` 目标（target），读取 ID/ONFI 参数页并逐 LUN 探测；FTL 给实际存在的 LUN 分配**紧凑 die 号**，维护 `(ch,ce,lun) ↔ die` 双向映射。**写策略**按 page 条带（低→高 `cw|plane|die|page|block`）选择首选 data die；**data die 以 L2P 条目里的 PBA 为唯一真值**，挂载后不再按 LBA 反推。HIL 不保存第二张 LUN 路由表。L2P 为全局映射区间（region）命名空间，映射区间有唯一归属 die（home die；决定映射页 / Journal / CP 归属），归属 die ≠ 数据 die（data die）。die 号用 BYTE，`0xFF` 为无效哨兵；单 die 时与旧布局逐位一致，多 die 时介质版本编入 die 数与拓扑哈希，拓扑变化 ⇒ 版本不符 ⇒ 首启格式化一次。

**容量口径表（每 die 后端 vs 全局；混了就会算错）**

| 量 | 口径 | 公式 | die=1 |
|---|---|---|---|
| `FTL_DIE_MAX` / `DIE_MAX` | 静态上限 / 运行时实际 die 数 | `CH_NUM × CE_NUM × LUN_NUM` / 扫描结果 | 1 / 1 |
| `FTL_BLOCK_TOTAL` | **每 die 后端** | `BLOCKS_PER_PLANE × PLANE_NUM` | 4096 |
| `FTL_CW_TOTAL` | **每 die 后端** | `FTL_BLOCK_TOTAL × PAGES_PER_BLOCK × CW_NUM` | 1,048,576 |
| `L2P_REGIONS_PER_INSTANCE` | **每 die 后端** | `FTL_CW_TOTAL ÷ 512` | 2048 |
| L2P 表大小 | **每 die 后端** | `FTL_CW_TOTAL × 4 B` | 4 MiB |
| `FTL_IU_TOTAL` | **全局** | `L2P_REGIONS_PER_INSTANCE × 512 × DIE_MAX` | 1,048,576（映射寻址空间） |
| `FTL_MAPPING_CAPACITY_BYTES` | **全局** | `FTL_IU_TOTAL × 512 B` | 512 MiB（映射空间，非主机容量） |
| `FTL_LBA_MAX` | **全局** | 数据块 × 64 页 × 4 CW × `DIE_MAX` | 868,352（424 MiB，0 坏块） |

多 die 时**每 die 后端的数字不变**（2048 region / 1,048,576 LBA），只有设备总量 ×`DIE_MAX`；条带粒度恒为 1 个 region = 512 LBA = 256 KiB。主机容量还要扣固定元数据 98 块/plane、OP 204 块/plane、Spare 50 块/plane（§2.3）。

**多 LUN 边界**：L2P cache 按 **die** 一份（每个 die 的 L2P 缓存）。同一 region 的 load / flush 只经它的 L2P 缓存，因此只有单一副本、不会分叉；同一 target 下的多个 LUN 各有自己的 L2P 缓存。跨 LUN superblock 条带、跨 LUN GC/WL 不在当前范围。

<a id="s2-2" name="s2-2"></a>

### 2.2 LBA / region / PBA / PAA / META

#### 映射单位

```
1 LBA = 1 IU = 1 CW = 512 B 用户数据
region_id = LBA >> 9   // 每 region 512 条 entry
entry_idx = LBA & 0x1FF
1 region = 512 × 4 B = 2048 B = 1 个 NAND 页主区
L2P 全表 = 2048 region × 2 KiB = 4 MiB（每 die 后端）
```

CW 级而非 4 KiB 级的理由：FC 的数据通路、加扰、CRC、ECC 都以 CW（512 B）为单位；
映射粒度与码字粒度一致，GC 搬移可以只搬页内仍有效的 CW，不产生粒度折算。

#### PBA 位布局（FTL 内部唯一地址货币）

> 下方 `packet-beta` 按网络约定 **bit 0 在左**，与 C 代码低位在右相反；读图时注意方向。

```mermaid
packet-beta
title PBA（本器件 LUN_ADDR_WIDTH = 0，共 24 bit）
0-1: "CW (2)"
2: "PLANE (1)"
3-6: "DIE (4)"
7-12: "PAGE (6)"
13-23: "BLOCK (11)"
```

**读图要点**：packet-beta 按 bit0 在左画，与 C 代码低位在右相反；低→高为
`cw|plane|die|page|block`。DIE 宽度 = `PBA_CH_WIDTH + PBA_CE_WIDTH + LUN_ADDR_WIDTH`
（本器件 2+2+0 = 4 bit），覆盖运行时全部 die；PBA 不再携带独立的 CH/CE/LUN 字段。

PBA 的打包 / 解包只在 FTL 的地址漏斗发生，上层不手写移位。物理块地址（PBA）→物理阵列地址（PAA）时把 DIE
字段拆回 `(ch,ce,lun)`；PAA→PBA 时反向收回 DIE。**PBA 的 die 是写入时选定的
data die，落盘后以 L2P 条目为唯一坐标**；LBA 的 page 条带只是写策略的候选，
不构成第二套数据归属。

#### Page 条带与顺序访问

主机 LBA 的**写策略**按 **page** 条带选择 data die：连续 8 个 LBA（一个 pair 页）
属于同一 die，下一页属于 `die + 1`（模 `DIE_MAX`）。因此：

- 多 die 顺序读写 / 组提交由 FTL 做 **die-major 顺序（die-major order）页序列（page run）**：先发完 die0 的全部页，
  再发 die1；同一 die 的相邻页 LBA 步长 = `DIE_MAX × FTL_LBA_PER_PAIR`。
- 读缓存（cache read）/ 缓存编程（cache program）序列按该步长续接；`ftl_cache_read_try` /
  `ftl_cache_write_try` 的 `lba_step` 参数就是这条坐标。
- 写序列的 Journal 在单 die（步长 8）走顺序映射页；多 die 步长 ≠ 8 时退回
  通用 Journal 页（显式 LBA），避免隐式坐标断裂。
- cache 页表的确认 / 填充页（dummy page）必须落在序列数据所在 die 的
  `ftl_ctx_s` 上（allocator 与执行上下文按 die 分开；FC 命令队列仍是设备共享）。

#### PAA 位布局（NAND 命令层）

```mermaid
packet-beta
title PAA（本器件 LUN_ADDR_WIDTH = 0，共 20 bit）
0-1: "CW (2)"
2-7: "PAGE (6)"
8: "PLANE (1)"
9-19: "BLOCK (11)"
```

**读图要点**：PBA/PAA 的 PAGE/PLANE 位序相反；跨层只经 pba_to_cmd 漏斗；LUN 只在 PAA 出现。

⚠ **PBA 与 PAA 的 PLANE/PAGE 位序相反**。`pba_to_paa` 是字段重排，不是掩码截取；
跨层转换只允许在 `pba_to_cmd` / `ftl_cmd_pba` 这个单一漏斗发生（§2.4）。

#### META（页内反向映射）

每个 CW 头 4 B 存**本 CW 的扇区 LBA**（由 FC 写入 `cmd->meta`）。它使 DRAM-less
的有效性判定成为可能：GC/重建逐页读回后，用 META 得到每 CW 的 LBA，再反查 L2P——
**L2P 仍指向本物理 CW 才算有效**。

**为什么是 approach ③（flash reverse mapping）**：有效位粒度必须等于映射粒度（per-CW），
但位图放哪有三派（arXiv 1504.01666 的归纳）——①GC 时扫页映射、②常驻逐页位图
（RAM ∝ 页数，DRAM 型常用）、③读页内 OOB/P2L 反查 L2P（RAM = 0，DRAM-less 常用）。
本仓无 DRAM（§1.2）⇒ 选 ③：不维护常驻逐页位图，`gc_read_page_with_lba` 从页内 META
取回 LBA 后反查 L2P；BST 只留 per-CW `valid_count` 聚合（GC 选 victim 用）。
同类实现：DFTL（OOB 存 LBA）、LeaFTL/VPFTL（P2L + L2P 交叉验证）、KIISE（DRAM-less）。

<a id="s2-3" name="s2-3"></a>

### 2.3 固定元数据区布局

固定元数据区在每个实例的每 plane 上占**相同的块号**（分片模型），块号由几何公式推出，不手写：

| 块号 | 分区 | 块数 | plane | 用途 |
|---|---:|---:|---|---|
| 0..31 | 目录检查点 | 32 | P0+P1 镜像 | Metadata Directory 的全量快照池，块内轮转 |
| 32..39 | Checkpoint | 8 | P0+P1 镜像 | Checkpoint Header + 块元数据快照 + 磨损快照池 |
| 40..41 | BBT | 2 | P0+P1 镜像 | 坏块位图池 |
| 42..45 | Journal | 4 | P0+P1 交错（单副本） | L2P 增量日志，环形 |
| 46..93 | L2P log | 48 | P0/P1 各自独立（每 region 主+备两份） | **固定预留**的 L2P region 日志区（48/plane，总 96 块 = 12 MiB：两份活数据 + 1× 工作余量） |
| 94..97 | metadata spare | 4 | P0+P1 | **共享**坏块替换池：只补 BBT / Checkpoint / Journal 的 BAD 缺额（BBT + sparing 主流形态） |
| 98.. | 用户数据 | — | P0+P1 | Free Pool / Open SB / Closed SB / OP / Spare |

⚠ 固定元数据分区不按「编译期块号直接使用」：候选池构建以名义区间
`[first, first+count)` 中在 plane_mask 所有 plane 上都非 BAD 的块作为候选，不足硬下界
时从 94..97 的 shared spare 补。候选表**不落盘**，每次开机由 BBT 重算；record 仍靠
sequence 扫描定位。运行期元数据块变坏时，元数据 job 重算候选池并让各池
重新定位（Journal/L2P 日志失块额外置 `BBT_FLAG_REBUILD_REQUIRED`，下次开机 full rebuild）。

各分区的**落盘结构 / 记录几何**见下表（结构体由各元数据模块定义；尺寸与页数全部由宏推导并编译期校验）：

| 分区 | 副本方式 | 落盘结构 | 条目/页 | 一条 record | 每块 record | 池内总量 |
|---|---|---|---:|---:|---:|---:|
| 目录检查点 | **P0+P1 镜像** | `md_dir_ckpt_page_s` + `md_entry_s`（主 8 页 + 备 8 页） | 256 条 | 16 页 | 4 | 32 块 × 4 = **128 条** |
| Checkpoint | **P0+P1 镜像** | Header + 块元数据快照 + **磨损快照** | Header 1 + 块元数据 4 + 磨损 16 页 | 21 页 | 3（64/21 向下取整） | 8 块 × 3 = **24 条** |
| BBT | **P0+P1 镜像** | `bbt_header_s` | 1 条 | 1 页 | 64 | 2 块 × 64 = **128 条** |
| Journal | P0+P1 交错（单副本） | `l2p_jrn_entry_s` + 16 B 页头 | 127 条 | 1 页（页即写单位） | 64 页 | 4 块 × 64 页 = **256 页 / 32,512 条** |
| L2P log | P0/P1 各自独立（每 region 主+备两份） | 裸 region 页（`L2P_REGION_SIZE` = 2 KB，无页头） | 1 region | 1 页 / region | 64 | 96 块 × 64 页 = **6144 region 页（固定预留）** |

⚠ **L2P log 区为什么固定预留**：L2P 表本体 = 2048 region × 2 KB = 4 MiB（32 块）；
每个 region 存**主+备两份副本**⇒ 活数据 64 块 = 8 MiB，
再留 1× 工作余量（current / 压缩目标 / 坏块）= 96 块 = 12 MiB，并**从用户容量扣除**。
主流主控把元数据放在独立预留区/独立介质（SPDK FTL 的 nvcache + 每 band 尾部 P2L；
spare 在 device formation 时从 surfaced capacity 扣除）。L2P 日志块若从 Free Pool 动态分配且不扣容量，碎片化后会在容量未满时写失败——所以动态借用必须有界。

可枚举视图是运行期分区表，每项
`md_partition_s { name, first_block, block_count, plane_mask, redundancy, table_bytes }`；
只有元数据块判据读这张表。`redundancy` = 每块容纳的 record 数，
Journal 不是 record 池，填 1。`plane_mask` 决定固定块在哪些 plane 上占用：
目录检查点/CP/BBT/Journal/L2P log = `METADATA_MIRROR_PLANE_MASK`（当前 2 plane ⇒ `0x03`；
L2P log 在每个 plane 上各留一段同号区间，region 页**不按 plane 镜像**，而是每个
region 自持**主+备两份记录**（`L2P_REGION_COPIES = 2`，见 §2.3.6）。

⚠ 上表「池内总量」是**池深策略的结果**，不是容量需求；任意时刻只有 1 条 record
是权威数据，其余是回退历史与磨损预算。池深为什么取 32 / 8 / 2 / 4、环形池如何
摊开磨损，见 §2.3.7。

⚠ 镜像池（目录检查点/CP/BBT）的**逻辑 record 数**与上表一致；每个 record 在 P0/P1 各存
一份 ⇒ **物理页用量与元数据写放大 ×2**（换的是单 plane 损坏仍可恢复）。Journal 是
单副本交错。**磨损计数（erase/read/ECC 健康）在 CP 记录里**，没有独立 Wear 块。

#### 2.3.1 目录检查点 —— Metadata Directory 的全量快照

**用途**：持久化「region → 当前位置」索引。一份完整 Directory = 一条 record。

**`md_entry_s`（7 B）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `type` | 1 B | 元数据类型（当前只有 `METADATA_TYPE_L2P_REGION`） |
| `id` | 2 B | L2P region_id |
| `pba` | 4 B | 该 region 页当前位置；`NAND_PBA_INVALID` = 未映射 |

**`md_dir_ckpt_page_s`（恰好 2048 B = 一页主区）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `magic` | 4 B | `DIR_CKPT_MAGIC`（"ANDIR"） |
| `sequence` | 4 B | 同一份 Directory 的各 chunk 相同；单调递增 |
| `chunk_index` / `chunk_count` | 2 + 2 B | 页序 / 总页数（= `DIR_CKPT_PAGE_COUNT` = 16，8 主 + 8 备） |
| `entry_count` | 4 B | 本页有效条目数（≤ 256） |
| `layout_version` | 4 B | 介质布局版本；不符 ⇒ 本页作废 |
| `dirty_gen` | 4 B | 本页**填充时刻**的 Directory 代数（整条 record 要求 16 页全部相同） |
| `entries[256]` | 1792 B | 256 × 7 B |
| `padding` | 232 B | 补齐到一页主区（头 24 B） |

**Record-level consistency**：一条 record 的 16 页跨多个 service loop 写；若写入
期间 Directory 有更新，早写的页是 old generation、晚写的是 new generation，在 media 上
看起来完全合法。load path 要求 16 页的 `sequence` 与 `dirty_gen` **全部一致**，否则整条
作废、回退到上一条一致记录（丢失的增量由 Journal replay 补回）。这消除了
"mixed-generation directory 被当作最新 snapshot 加载 ⇒ 两个 generation 的 entry 在
复用过的页上互相碰撞（两个 region 指向同一页）"的路径。

**几何**：2048 条 Directory ⇒ 8 页主 + 8 页备 = 16 页/record；每块 4 条 record；池 32 块 ⇒ 128 个槽位。
**副本**：P0+P1 镜像——同一页用多平面（multi-plane）编程写两个平面（plane）；读侧任一副本有效。
读取时扫池找「整条校验通过」中 sequence 最大者；任一条完整 record 都能独立重建
整个 Directory。SRAM 常驻副本是 `md_dir_cache_s.entries[2048]`（2048 × 7 B =
14,336 B），启动时从目录检查点加载。

#### 2.3.2 Checkpoint —— L2P 水位 + 块元数据快照

**用途**：记录「Journal 回放起点」和「块元数据快照」，让开机不必全盘重建。

**`cp_header_s`（恰好 2048 B = 一页主区，95 字 + lifetime 块）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `magic` / `sequence` | 4 + 4 B | `CP_MAGIC` / 本池单调序号（最新有效胜） |
| `timestamp` | 4 B | 写 Header 时的毫秒时钟快照 |
| `region_count` | 4 B | 本次 CP 覆盖的 region 数 |
| `region_bitmap[64]` | 256 B | 本 die 的 2048-bit 局部脏位图（哪些 region 在本次 CP 中） |
| `journal_sequence` | 4 B | Journal 截断水位：回放只取 sequence 之后 |
| `barrier_wal` | 4 B | **检查点屏障 WAL（checkpoint barrier WAL）**（同一 CP 纪元所有 die 相同；boot 共识的唯一键） |
| `layout_version` | 4 B | 介质布局版本（v17 起含本字段） |
| `block_word_count` / `block_word_bytes` / `block_page_count` | 4 + 4 + 4 B | 块元数据快照几何（4096 / 2 / 4；0 = 无快照） |
| `block_crc32` | 4 B | 块元数据快照 words 的 CRC32 |
| `wear_entry_count` / `wear_entry_bytes` / `wear_page_count` | 4 + 4 + 4 B | 磨损快照几何（4096 / 8 / 16；0 = 无快照） |
| `wear_page_crc[16]` | 64 B | 磨损快照每页的 CRC32（16 页各一枚） |
| `record_pages` | 4 B | 本条 record 页数（= 1 + 块元数据页数 + 磨损页数 = 21） |
| `lifetime` | 84 B | 终身计数块（magic/version/crc32 + 本 die 计数；自描述） |
| `padding` | 1584 B | 补齐到一页主区 |

**块元数据快照（4 页 = 8 KB）**：每块一个 **16-bit word**，位域
`valid_count[10] | state[3] | temp[1] | pool[2]`；按 4096 块顺序打包。
编码来源 = BST state + OP/Spare 池归属；**live L2P 日志块以 Directory 为准强制编码
`LOG + no-pool`**（即使 BST 因历史路径停在 NONE），否则下次开机校验会整份拒绝
。

**磨损快照（16 页 = 32 KB）**：每块一个 **8 B 条目**（`erase 4 / read 2 /
last_ecc 1 / flags 1`，`flags = rising_count:4 | health:2 | rsv:2`），按全局块号（gblock）稠密排列；
每页 256 条，页内 CRC 写在 Header 的 `wear_page_crc[]`。

**顺序不可倒**：块元数据页 + 磨损页先写，Header 最后写（Header 是 commit 页）。

**几何**：一条 record = 21 页；每块 3 条（64/21 向下取整，块尾 1 页不用）；池 8 块 ⇒ 24 条。
**副本**：P0+P1 镜像，Header、块元数据页、磨损页都写两份；读侧整条快照从同一个 plane 读，
CRC/读失败再换另一个 plane。

#### 2.3.3 BBT —— 坏块位图

**用途**：持久化坏块表；开机加载后重建 BST 的 BAD 位。

**`bbt_header_s`（540 B，packed）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `magic` / `sequence` | 4 + 4 B | `BBT_MAGIC` / 单调序号 |
| `total_blocks` / `bad_count` | 4 + 4 B | 总块数 / 坏块数 |
| `reserved[3]` | 12 B | 保留（写 0） |
| `bad_map[512]` | 512 B | 4096 bit，一位一个 gblock（1 = 坏） |

**几何**：一条 record = 1 页（540 B ≤ 2048 B）；每块 64 条；池 2 块 ⇒ 128 条。
**副本**：P0+P1 镜像；读侧任一副本有效。

**校验**：`magic` + `total_blocks == FTL_BLOCK_TOTAL`（后者是布局兼容性的代理判据）；
无本层 CRC——页完整性由 FC 的 per-CW CRC + ECC 保证。

**写模型**：只追加、环形轮转、最新有效胜。标坏幂等（已 BAD 不重复计数、
不重复消耗 Spare）；dirty 置位同时推进 `dirty_gen`，写 job 完成时只有代际未变才清
dirty（覆盖“写飞行期间又标坏”的丢更新窗口）。同步 `bbt_store`（开机/格式化）与异步
`bbt_handle`（后台攒批）写出的 record 格式一致。

**工厂标记**：只在空片读 Page 0 的 `spare[0]`（列 2048）；用过的介质该字节是 FTL 数据，
介质已有 FTL 数据判据拒绝重扫。列读失败（含 NAND 错误）保守判坏。

#### 2.3.4 Journal —— L2P 增量日志（环形）

**用途**：写确认（写确认ation）路径先追加一条 L2P 更新；掉电后回放恢复「目录检查点之后的增量」。

**页头（16 B）**：magic 4 + page_seq 4 + entry_count 2 + block_seq 2 + base_lba 4。

**`l2p_jrn_entry_s`（16 B，packed）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `lba` | 4 B | 逻辑地址（全局 LBA） |
| `old_pba` | 4 B | 更新前位置（就地合并保留首条；回放的块元数据增量用它做 `valid_sub`） |
| `new_pba` | 4 B | 更新后位置（回放按此写 L2P） |
| `sequence` | 4 B | 全局单调序号（回放按 `(page_seq, 页内下标)` 定序） |

**几何**：每页 127 条（⌊(2048−12)/16⌋）；每块 64 页；**4 块环形**（`JOURNAL_BLOCKS =
CW_NUM`）⇒ 总容量 4 × 64 × 127 = **32,512 条**。块写满 ⇒ 擦环形下一块再续写；
Checkpoint 成功后按 `journal_sequence` 截断/回收。
**副本**：**单副本**，页号奇偶交错到 P0/P1（不是镜像——日志写频率最高，镜像会 2× 写放大）。
因此换块擦除必须用 `OP_ERASE_BLOCK_MULTI_PLANE`，否则 P1 的页不会被擦。

#### 2.3.5 磨损/读计数 —— 并入 Checkpoint（软状态）

**用途**：持久化每块的擦除计数、读计数和 ECC 健康，供动态/静态 WL 与 Read Recovery 使用。

**磨损计数随 Checkpoint 落盘，不占独立块**：计数随 Checkpoint 一起落盘（块元数据 4 页 +
磨损 16 页 + Header 1 页 = 21 页/record）。这样计数与块元数据**原子提交**，且随 CP 池
轮转（不是固定热点）。CP 间隔就是持久化窗口：CP 期间的计数变化允许漏到下一个 CP。

**`cp_wear_entry_s`（8 B，按 gblock 稠密排列，下标即块号）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `erase_count` | 4 B | 擦除计数（动态/静态 WL 的唯一输入） |
| `read_count` | 2 B | 主机读 + GC/WL 搬移读累加（read disturb）；擦除成功清零 |
| `last_ecc` | 1 B | 上次读的 ECC 纠正 bit 数 |
| `flags` | 1 B | `rising_count:4`（bit0..3）+ `health:2`（bit4..5）+ 保留 2 bit |

> **主流对照（有出处）**：擦除计数必须持久化，否则跨重启归零、WL 失效
> （`docs/design/storage_controller_design.md` §5.5）；read disturb 用
> 读计数/刷新/GC 搬移（同文档失效模式表）。**"计数随 CP 快照落盘"的具体形态是本仓
> 设计**——主流也会把 per-block 元数据放进块描述符（block descriptor）/检查点，但具体布局
> 无统一标准。

#### 2.3.6 L2P region 日志区（固定预留，属于固定元数据）

Directory 指向的 region 页优先放在**固定预留的 L2P 日志区** `[46,94)/plane`（48 块/plane，
总 96 gblock = 12 MiB：每 region 主+备两份 = 64 块，再留 1× 工作余量；见 §2.3 主表）；
固定区满时允许从 **OP 池**有界借用（`L2P_LOG_BORROW_MAX = 8` 块 = 1 MiB）：

- **一页 = 一个 region 副本**：2048 B = 512 × 4 B `DWORD`（无页头）；
 每条目是一个 CW 的物理位置，`NAND_PBA_INVALID` = 未映射。每次 flush 取两个相邻槽，
 写主/备两份内容相同的页。
- **一块 = 64 页 = 64 个 region 副本**；只追加，块满先取固定区下一块（`md_log_alloc`），
 固定区无空闲块时再借用户块；live 位图 归零 ⇒ `reclaim.bitmap` ⇒ 后台擦除后
 `md_log_release`：固定块置 NONE，借来的块回 OP 池（§3.6）。
- **动态块的识别**：`dir->l2p_live[g] != 0`（Directory 条目的账本）是
 元数据块判据的唯一动态判据，借来的块因此不会被当作普通用户块回收，
 full metadata rebuild 也会把它当 LOG 跳过。
- **压缩**：主判据是 **free 水位**（固定区空闲块 ≤ `L2P_LOG_FREE_WATERMARK = 8`），
 辅以 `live > L2P_LOG_COMPACT_TRIGGER`（= 64，两份活数据的理想水位）。一次新生块可连续搬多个稀疏
 victim；日志区取 L2P 表（4 MiB = 32 块）的 **3×**（两份副本 + 1× 余量），余量给
 current / 压缩目标 / 坏块。
- **容量已扣**：`FTL_HOST_DATA_BLOCKS_PER_INSTANCE` 用 `FTL_METADATA_AREA_END`。
 L2P 日志块若从 Free Pool **无界**取块且不扣容量，碎片化后会在容量未满时写失败——所以动态借用必须有界。
- **未映射不占闪存**：Directory 为每个 region 预登记 `NAND_PBA_INVALID`，读取该
 region 时 L2P cache 直接合成全 `INVALID` 的行，**不发 NAND 读**。

#### 2.3.7 共同写模型：环形池为什么这样写

**固定元数据块唯一的磨损均衡**

固定元数据块（目录检查点 / Checkpoint / BBT / Journal / **L2P 日志区**）**不在 Free Pool 里**，GC 与 WL
都管理不到它们（§3.9.3：这些块的 pool 归属是 NONE）。因此，对这些块而言，
**池内环形轮转是唯一的磨损均衡手段**。如果只在一个固定块/固定页上反复擦写：

- **不擦就重写**：NAND 只能 1→0，对已编程页二次编程 = 新数据 AND 旧数据
 = **静默损坏**。
- **擦同一块再写**：该块承担全部元数据擦除 ⇒ **单块热点**，先达到 P/E 上限
 ⇒ 早期坏块。


**定量：环形池摊开的是单块磨损，不是总擦除数**

设池 N 块、每块 R 条 record、每条 record 对应 W 次主机写：

| 量 | 公式 | 含义 |
|---|---|---|
| 每条 record 的块擦除 | `1 / R` | 与 N 无关 |
| 写 T 条 record 的总擦除 | `T / R` | 与 N 无关；环形池**不省擦除** |
| 单块擦除次数 | `T / (R × N)` | 随 N 线性下降 |
| 单块擦除间隔（主机写） | `N × R × W` | 池越深，同一块两次擦除隔得越久 |
| 池可承受 record 数 | `≈ N × R × P/E 上限` | N 块各自贡献 P/E 预算 |

所以环形池降低的是「任何单块先到寿命终点」的概率；代价是把 N 个块从用户容量里划走。

**共同写模型：这些规则同时给出掉电安全**

- **只追加**：元数据页只写擦除态页；对已编程页二次编程 = 新数据 AND 旧数据 = 静默损坏。
- **带 sequence**：每条 record 带单调序号；池内写序 == sequence 序；读取取
 「整条校验通过」中 sequence 最大者（**不取半条**）。
- **池内轮转**：块满 ⇒ 擦池内下一块 ⇒ 从页 0 续写；`block_count >= 2` 是硬要求
 —— 1 块池换块时会擦掉唯一有效副本。
- **完整性**：元数据页统一用 `FTL_PAGE_CFG_META` 写（FC per-CW CRC + ECC）；
 结构体本身**无独立 CRC**（例外：Checkpoint 的块元数据快照有 `block_crc32`）。
- **版本**：目录检查点页与 Checkpoint Header 都带 `layout_version`；不符 ⇒ 该 record
 作废，开机自动全片格式化。
- **所有元数据块都是固定预留的**（含 L2P 日志区 46..93/plane）。区别只在写模型：
 目录检查点/CP/BBT 是 record 池、Journal 是页环形、L2P 日志是 region 追加日志。

**池深是策略旋钮，不是磨损推导**

| 池 | 块数 | 性质 | 依据 |
|---|---:|---|---|
| 目录检查点 | 32 | 策略 | 固定根 + 专用元数据块池的主控形态；本仓磨损不是约束，32 不是按 P/E 算出来的 |
| Checkpoint | 8 | 策略 | 无容量下界论证；`>= 2` 是硬约束 |
| BBT | 2 | **最小合法池** | 2 块是环形池下限；1 页/条 × 64 页/块 ⇒ 128 条，不是"开大了" |
| Journal | 4 = `CW_NUM` | 容量策略 | 容纳两次 Checkpoint 之间的映射更新；85%/95% 水位兜底 |
| L2P log | 96（48/plane） | 容量策略 | 每 plane 活数据 32 块（2048 region × 主备 2 份 ÷ 64 页/块）；再留 1× 工作余量 ⇒ 48/plane，总 96 块 = 12 MiB；current / 压缩目标 / 坏块 |

⚠ §2.3 主表的「池内总量」（目录检查点 256 / CP 24 / BBT 128 / Journal 32,512 /
L2P log 6144 region 页）是
上表池深 × 每块 record 数的**结果**，不是容量需求；任意时刻只有 1 条 record 是
权威数据，其余是回退历史与磨损预算。

**代价**

- 容量：固定元数据区（含固定 L2P 日志区）98 个块号 × 2 plane = 196 个物理块 ×
 128 KiB = **24.5 MiB ≈ 原始 512 MiB 的 4.8%**（主机容量还要再扣 OP/Spare，见 §2.1）。
- 启动：`md_ring_locate` 快路径要读每个块的末条 record（O(块数) 次页读），
 池越深启动扫描越久。

**设计取舍**

- SPDK FTL 把 Superblock 常驻 cache 并镜像到 base device，nvcache chunk 按顺序写
 （<https://spdk.io/doc/ftl.html>，索引见 `docs/reference/README.md` §A4）——"固定根 + 顺序 chunk"与本节形态同构。
- 磨损均衡的通用原则见 `docs/design/storage_controller_design.md §5.5`：
 P/E 有限 ⇒ 必须把擦除摊平。
- **具体深度 32 / 8 / 2 / 4 是本仓自定**——公开资料没有对应的数值。

完整对照见 `controller_target_features.md` §4.3 / §4.4。

- **固定池的副本策略**：
 - **目录检查点 / Checkpoint / BBT：P0+P1 镜像**。同一条 record/页用 multi-plane program
 一次写进两个 plane 的同 block/page（`ftl_async_write_page_mirror`）；读侧任一副本
 有效即可，一个 plane 损坏仍能恢复。运行期写走异步提交 + 完成服务；同步镜像写只在
 开机/格式化（没有服务泵可等）使用。
 - **Journal：P0+P1 页号奇偶交错**（偶页 P0、奇页 P1），是**单副本**而不是镜像——
 日志写频率最高，镜像会 2× 写放大。因此它的换块擦除**必须**用
 `OP_ERASE_BLOCK_MULTI_PLANE`（否则 P1 页不会被擦，回绕后二次编程）。
 - **L2P region log：每 region 主+备两份**（`L2P_REGION_COPIES = 2`）。两份是同一次
 flush 串行写入的两个槽（同页不同位置），Directory 登记两个 PBA；读侧主副本失败
 自动回退备副本并交换主备。不是按 plane 镜像（两份可以落在同一 plane）。
 - **磨损计数随 Checkpoint 记录落盘，不占独立块**：随 Checkpoint 记录一起落盘（§2.3.5）；用户数据从块号
 `FTL_METADATA_AREA_END`（= 98）起。
- 这条布局满足"预留必用"：P1 的目录检查点/CP/BBT 块是**真实副本**，不是闲置。
 元数据块判据按 `(plane & plane_mask)` 判固定块。

#### 2.3.8 结构分布图（一）：空间布局

> 表给精确尺寸，图给空间关系。**尺寸/字段以本章表格为准**；
> 改布局时表与图两处同步。

**① 每个 die 的 plane / 块号分布**

```text
P0 [ 目录检查点 0..31 ][ Checkpoint 32..39 ][ BBT 40..41 ][ Journal 42..45 ][ L2P log 46..93 ][ shared spare 94..97 ][ User 98..2047 ]
P1 [ 目录检查点'0..31 ][ CP'32..39   ][ BBT'40..41 ][ Journal 42..45 ][ L2P log'46..93 ][ shared spare 94..97 ][ User 98..2047 ]
  \____ mirror ____/\_____ mirror _____/\____ mirror __/\__ interleave _/\____ per-plane ____/\____ shared ____/
```

- **镜像**：同一条 record/页在 P0、P1 各存一份；读侧任一副本有效即可。
- **交错**：Journal 的逻辑页 i 落在 plane `i & 1`（偶页 P0、奇页 P1），是**单副本**。
- **用户区**：块号 98 起在两个 plane 都是用户数据（磨损计数已并入 CP）。

**② 池 → 块 → 页 → record → entry（目录检查点示例）**

```text
目录检查点池
├─ 32 个块号（每个块号在 P0、P1 各一个物理块；两份内容相同）
│ └─ 块 b（64 页，128 KiB）
│  ├─ record 0 pages 0..15
│  ├─ record 1 pages 16..31
│  ├─ record 2 pages 32..47
│  └─ record 3 pages 48..63  ← 4 条 record/块（16 页/条）
│
├─ 每条 record = 16 页 = chunk 0..15（chunk 0..7 主，chunk 8..15 备）
│ ├─ chunk 0: page 0 → entry 0..255
│ ├─ chunk 1: page 1 → entry 256..511
│ ├─ ...
│ ├─ chunk 7: page 7 → entry 1792..2047
│ └─ chunk 8..15: page 8..15 → chunk 0..7 的备份副本
└─ 一条 record = 整份 Directory 快照（2048 条 entry）
```

一个 chunk 的页内布局：

```mermaid
block-beta
  columns 5
  space:1 b3["Byte 3"] b2["Byte 2"] b1["Byte 1"] b0["Byte 0"]

  r00["DW 00"] magic["magic"]:4
  r01["DW 01"] seq["sequence"]:4
  r02["DW 02"] ci["chunk_index"]:2 cc["chunk_count"]:2
  r03["DW 03"] ec["entry_count"]:4
  r04["DW 04"] lv["layout_version"]:4
  r05["DW 05"] dg["dirty_gen"]:4

  d1["......  entries[256]（256 × 7 B = 1792 B，偏移 24..1815；每项 type 1 / id 2 / pba 4）  ......"]:5
  r454["DW 454"] pad["padding（DW 454–511，58 × 4 B = 232 B）"]:4
```

**读图要点**：一张图就是整页；DW 行是 4 B，顶部 Byte 3..0 是行内字节序；`entries[256]` 每项 7 B，不对齐 DW 网格，所以压成一行并标出元素布局；padding 从 DW 454 起补齐到 2048 B。

**③ 其余池的块内排布**

```text
Checkpoint 块（64 页；一条 record = 21 页）
├─ page 0..20 record 0 (page 0 = Header；page 1..4 = 块元数据；page 5..20 = 磨损快照)
├─ page 21..41 record 1
├─ page 42..62 record 2
└─ page 63  未用（64 / 21 向下取整）

BBT 块（64 页；一条 record = 1 页）
└─ page 0..63 = record 0..63（每页 540 B header + padding）

Journal 块（4 个块号 × 64 页；页是写单位）
├─ page 0..63；逻辑页 i 的 plane = i & 1（偶页 P0、奇页 P1）
└─ 每页：16 B 页头 + 127 × 16 B entry = 2048 B（无余量）

CP 磨损快照（16 页 × 256 条 × 8 B；随 Checkpoint 记录落盘）
├─ 每条：erase 4 / read 2 / last_ecc 1 / flags 1
├─ page p 覆盖 gblock p×256 .. p×256+255
└─ 每页 CRC 存在 Header 的 wear_page_crc[p]

L2P region（固定日志区 46..93）
├─ 一页 = 512 × 4 B DWORD = 2048 B（无页头）
└─ 一块 = 64 页 = 64 个 region
```

**④ 关键结构的字段布局**

```mermaid
block-beta
  columns 5
  space:1 b3["Byte 3"] b2["Byte 2"] b1["Byte 1"] b0["Byte 0"]

  r00["DW 00"] magic["magic"]:4
  r01["DW 01"] seq["sequence"]:4
  r02["DW 02"] ts["timestamp"]:4
  r03["DW 03"] rc["region_count"]:4

  r04["DW 04"] bm["region_bitmap[0]"]:4
  d1["......  region_bitmap[1..63]（DW 05–67，63 × 4 B）  ......"]:5

  r68["DW 68"] js["journal_sequence"]:4
  r69["DW 69"] bw["barrier_wal"]:4
  r70["DW 70"] lv["layout_version"]:4
  r71["DW 71"] bwc["block_word_count"]:4
  r72["DW 72"] bwb["block_word_bytes"]:4
  r73["DW 73"] bpc["block_page_count"]:4
  r74["DW 74"] bcrc["block_crc32"]:4
  r75["DW 75"] wec["wear_entry_count"]:4
  r76["DW 76"] web["wear_entry_bytes"]:4
  r77["DW 77"] wpc["wear_page_count"]:4

  r78["DW 78"] wcrc["wear_page_crc[0]"]:4
  d2["......  wear_page_crc[1..15]（DW 79–93，15 × 4 B）  ......"]:5

  r94["DW 94"] rp["record_pages"]:4
  l1["......  lifetime（DW 95–115，21 × 4 B = 84 B）  ......"]:5
  d3["......  padding（DW 116–511，396 × 4 B = 1584 B）  ......"]:5
```

**读图要点**：一张图就是整页；DW 行是 4 B，顶部 Byte 3..0 是行内字节序；`region_bitmap[64]` 与 `wear_page_crc[16]` 是重复数组，各保留一行代表 + 一行 `......`；`......` 行给出重复范围、元素数和总字节；lifetime / padding 同样压缩。完整字段语义见 §2.3.2。

```mermaid
block-beta
  columns 5
  space:1 b3["Byte 3"] b2["Byte 2"] b1["Byte 1"] b0["Byte 0"]

  r00["DW 00"] magic["magic"]:4
  r01["DW 01"] seq["sequence"]:4
  r02["DW 02"] tb["total_blocks"]:4
  r03["DW 03"] bc["bad_count"]:4

  r04["DW 04"] res0["reserved[0..3]"]:4
  r05["DW 05"] res1["reserved[4..7]"]:4
  r06["DW 06"] res2["reserved[8..11]"]:4

  r07["DW 07"] bm0["bad_map[0]"]:4
  d1["......  bad_map[1..126]（DW 08–133，126 × 4 B）  ......"]:5
  r134["DW 134"] bm1["bad_map[127]"]:4
```

**读图要点**：一张图就是整页 540 B；`reserved[12]` 占 DW 04–06；`bad_map[512]` 是 4096 bit、每 bit 一个 gblock，按 DWORD 重复 128 次，只保留首尾并省略中间；`......` 行给出范围与字节数。

```mermaid
block-beta
  columns 5
  space:1 b3["Byte 3"] b2["Byte 2"] b1["Byte 1"] b0["Byte 0"]

  r00["DW 00"] magic["magic"]:4
  r01["DW 01"] ps["page_seq"]:4
  r02["DW 02"] ec["entry_count"]:2 bs["block_seq"]:2
  r03["DW 03"] bl["base_lba"]:4

  r04["DW 04"] e0["entry[0].lba"]:4
  r05["DW 05"] e1["entry[0].old_pba"]:4
  r06["DW 06"] e2["entry[0].new_pba"]:4
  r07["DW 07"] e3["entry[0].sequence"]:4

  d1["......  entry[1..126]（126 × 16 B = 2016 B，DW 08–511）  ......"]:5
```

**读图要点**：一张图就是整页 2048 B；前 16 B 页头，后面 127 个 16 B entry，无 padding；`entry[0]` 展开成 4 个 4 B 字段，其余 126 个用 `......` 压缩；DW 行是 4 B。

```mermaid
block-beta
  columns 5
  space:1 b3["Byte 3"] b2["Byte 2"] b1["Byte 1"] b0["Byte 0"]

  r00["DW 00"] erase["erase_count"]:4
  r01["DW 01"] read["read_count"]:2 ecc["last_ecc"]:1 flags["flags（0–3 rising / 4–5 health / 6–7 保留）"]
```

**读图要点**：一条磨损记录 8 B；DW 00 是 `erase_count`，DW 01 由 `read_count 2 B + last_ecc 1 B + flags 1 B` 横向拼成；flags 位定义写在标签里，不再另起表。

L2P region 页（2048 B）：512 × DWORD（4 B）数组；`NAND_PBA_INVALID` = 未映射。该页是数组而不是字段布局，保留文字说明。

**⑤ 镜像写 / 读回退（运行期 async）**

```mermaid
sequenceDiagram
    autonumber
    participant W as 元数据写入者
    participant N as NAND
    participant R as 读取者
    W->>N: multi-plane program P0 page N + P1 page N
    N-->>W: 完成
    R->>N: 读 P0 page N
    alt P0 有效
        N-->>R: 数据
    else P0 无效
        R->>N: 读 P1 page N
        alt P1 有效且 seq 匹配
            N-->>R: 数据
        else P1 无效
            R-->>R: 回退上一条 record
        end
    end
```

**读图要点**：两 plane 同页镜像；读主副本失败回退备；seq 不匹配回退上一条 record。

#### 2.3.9 结构分布图（二）：池间流转

> 本节回答"数据从哪来、什么时候被替换、掉电后从哪恢复"，把各池串起来。
> 精确时序以本文流程与 §3.6 / §3.7 / §3.8 为准。

**① 各池的"产生 → 消费 → 替换/回收 → 恢复"**

| 池 | 产生（谁写） | 消费（谁读） | 替换 / 回收 | 掉电后 |
|---|---|---|---|---|
| **目录检查点** | `md_commit_region` 置脏 → CP/后台 job 组页写 | 开机 `md_load` | 池内 ring：块满轮转；最新 sequence 胜；旧块整块擦 | 重建 Directory；缺页回退"未映射" |
| **Checkpoint** | CP job：快照 bitmap → flush region → flush 目录检查点 → 写块元数据快照 + 磨损快照 → 写 Header | 开机 `cp_pool_find_latest` + `cp_block_table_load` / `cp_wear_table_load` | 池内 ring：8 块 × 3 条（21 页/条）；最新 sequence 胜 | Header 给 Journal 水位；块元数据快照给 state/valid/temp/池归属；磨损快照给 erase/read/rr |
| **BBT** | 出厂扫描 / 运行时标坏 → BBT job | `bbt_init`（开机） | 池内 ring：2 块 × 64 条；最新 sequence 胜 | 坏块图；无有效 BBT 时按空片/拒扫策略 |
| **Journal** | 每次 host 写确认 `jrn_append` | 开机 Journal 回放；CP 截断 | 4 块环形：页满换块；CP 按水位截断 | 回放 `seq > CP journal_sequence` 的条目 |
| **磨损计数（CP 内）** | 运行时 `erase/read/rr` 更新 BST → CP job 组页 | 开机 `cp_wear_table_load` | 随 CP record 轮转覆盖；无独立回收 | 从 CP 磨损快照回填；丢失只退化 WL（软状态） |
| **L2P region log**（固定预留区） | L2P cache 刷脏 → `md_slot_pair_append` + FC 写 | cache miss 读回；GC/compaction | 块满换块（固定区）；`l2p_live==0` → `reclaim.bitmap`；活块数 >64 → compaction | Directory 指向最新页；Journal 补差量 |
| **Directory（SRAM）** | `md_commit_region` / journal replay 写入 cache 后 flush | L2P lookup；目录检查点快照源 | 覆盖 entry；目录检查点全量落盘 | 目录检查点重建 Directory；Journal 回放补 L2P cache 增量 |

**② 上电恢复顺序（逻辑依赖）**

```mermaid
flowchart TD
 PWR["上电"] --> BBTI["bbt_init: BBT 或出厂扫描"]
 BBTI --> POOL0["md_pool_build_all: 元数据候选池"]
 POOL0 --> JI["jrn_init: Journal 游标"]
 JI --> MDL["md_load: 目录检查点 → Directory"]
 MDL --> VER["pfr_media_check_format: CP 介质状态"]
 VER -- "NO_RECORD / 版本不符" --> FMT["全片格式化（两阶段 BBT）"]
 VER -- "I/O 错误" --> HALT["拒绝格式化 / 启动失败"]
 VER -- "CURRENT" --> BR["pfr_boot_recovery"]
 FMT --> BR
 BR --> JS["jrn_page_scan_latest"]
 JS --> CPF["cp_pool_find_latest"]
 CPF -- "无 CP" --> FRESH["fresh: full metadata rebuild → carve"]
 CPF -- "有 CP" --> LS["块元数据 + 磨损快照 load"]
 LS -- "干净关机" --> CL["块元数据快照恢复"]
 LS -- "异常掉电" --> JR["jrn_replay"]
 CL --> F4["F4 按 bitmap 逐 region 预载"]
 JR --> F4
 F4 --> POOL["probe + build pools + Spare 补池（快照路径）"]
 POOL -- "失败" --> FB["reset → full metadata rebuild → carve"]
 POOL -- "成功" --> LOOP["superloop"]
 FRESH --> LOOP
 FB --> LOOP
```

**读图要点**：上电顺序 BBT→候选池→Journal→Directory→介质判定；格式化两阶段；恢复分快照/回放/rebuild。

**③ 运行期写入 + Checkpoint 流转**

```mermaid
sequenceDiagram
 participant H as Host
    autonumber
 participant F as FTL 数据路径
 participant J as Journal
 participant L as L2P cache
 participant LB as L2P log block
 participant D as Directory SRAM
 participant A as 目录检查点
 participant C as Checkpoint
 H->>F: write LBA
 F->>F: FC program 用户页（数据块）
 F->>J: jrn_append(lba, old_pba, new_pba, seq)
 F->>L: l2p_write（行 DIRTY）
 L->>LB: flush region 页（append slot）
 LB-->>D: md_commit_region(region → new PBA)
 D->>D: l2p_live 旧减/新加；归零 → reclaim.bitmap（擦前若 dirty 先写目录检查点）
 Note over C: CP 触发（水位 / 定时 / 强制）
 C->>L: 快照脏 bitmap + journal 水位
 C->>LB: flush 脏 region
 C->>A: flush Directory（全量快照）
 C->>C: 写块元数据 + 磨损快照，再写 Header（commit）
 C->>J: truncate（水位之前的条目）
```

**读图要点**：写先 FC 编程，再 Journal/L2P；映射区间（region）回写经 Directory commit；CP 先 flush 再快照/截断。

**④ GC / 回收 / 压缩如何影响各池**

```mermaid
flowchart LR
 FP["Free Pool 低水位"] --> GC["GC 选 victim 数据块"]
 GC --> MV["搬有效 CW → 新块"]
 MV --> CL["关闭 / 擦除 victim；更新 BST"]
 CL --> BBTJ["BBT job（如有坏块）"]
 CL --> WJ["BST 计数更新（随下次 CP 落盘）"]
 L2P["L2P log block l2p_live == 0"] --> RP["reclaim.bitmap"]
 RP --> RJ["MD job RECLAIM：dirty 先写目录检查点 → 单 plane 擦 → 固定日志区置 NONE"]
 COLD["活日志块 > 64 / 冷热混合"] --> MC["MD job 压缩：多个稀疏 victim 搬进新生块 → 目录检查点 → 擦 victim"]
 MC --> RP
```

**读图要点**：水位触发 GC；l2p_live 归零才可回收；活块多时触发压缩。

**⑤ 掉电持久性映射**

| 数据 | 最后落点 | 掉电后怎么恢复 |
|---|---|---|
| 用户数据 | data block 页 + 页内 META（CW 的 LBA） | ECC；读重试（read retry）在本器件不可用，RAID 关闭 |
| L2P 增量 | Journal（lba / old_pba / new_pba / seq） | replay `seq > CP journal_sequence` |
| L2P region 页 | L2P 日志块（log block，Directory 指向最新页） | Directory 加载后按 PBA 读回 |
| Directory | 目录检查点（全量快照，P0+P1 镜像） | `md_load` 取最新完整 record |
| 块元数据快照 | Checkpoint（4 页 word，P0+P1 镜像） | `cp_block_table_load`；失败走 full metadata rebuild |
| 坏块图 | BBT（P0+P1 镜像） | `bbt_init`；运行时标坏兜底 |
| 磨损/读计数 | Checkpoint 磨损快照（16 页，P0+P1 镜像，软状态） | `cp_wear_table_load`；丢失只退化 WL |

**⑥ 池内轮转 / 替换的时间线**

```text
目录检查点 / BBT（record 池）
 slot 0 → slot 1 → … → slot N-1 → slot 0 → …
 写满一块 ⇒ 擦池内下一块 ⇒ 从该块 slot 0 续写
 读：扫池，取「整条校验通过 + sequence 最大」；旧 record 不单独擦，随块轮转一起擦

Journal（页环形）
 page 0 → … → page 63 → block+1 page 0 → … → block 0（先擦环形下一块）
 CP 成功后按 journal_sequence 截断/预擦；回放只取 seq > CP 水位

Checkpoint（21 页/record：Header 1 + 块元数据 4 + 磨损 16）
 slot 0 → slot 1 → slot 2 → 下一块 slot 0 → …
 每条 record 覆盖一块元数据 + 一份磨损快照；磨损计数随 CP 覆盖式更新

L2P region log（固定预留区，追加块）
 region 页追加到当前块 page 0..63 → 从固定区取下一块 page 0
 l2p_live 归零 ⇒ reclaim.bitmap ⇒（dirty 先写目录检查点）⇒ job 异步擦除 → 固定区置 NONE
 活日志块 > 64 ⇒ compaction：多个稀疏 victim 搬进同一新生块 → 目录检查点落盘 → 擦 victim
```

<a id="s2-4" name="s2-4"></a>

### 2.4 单一坐标与转换漏斗

| 坐标 | 值域/含义 | 谁拥有 |
|---|---|---|
| **全局 LBA** | `0 .. FTL_LBA_MAX-1`；host 与数据通路使用 | FTL 地址编码 / L2P cache |
| **局部 region** | 每 die 后端 `0 .. L2P_REGIONS_PER_INSTANCE-1`；映射页落盘位置 | `l2p_global_to_local_region` |
| **gblock** | `plane × BLOCKS_PER_PLANE + block`；BST/池的唯一索引 | `bst.h` 的 `ftl_gblock*` |
| **PBA** | FTL 物理地址（含 ch/ce/lun） | FTL 私有地址编码（§2.2） |
| **PAA** | 芯片内地址 | `nand_config.h` |

约束：

- 同一语义只允许一套坐标。`gblock` 与“per-plane block + plane”不得在业务代码里各算各的；
 一律 `ftl_gblock` / `ftl_gblock_plane` / `ftl_gblock_block`。
- 全局 region 与局部 region 的转换只在 `l2p_global_to_local_region` /
 `lba_2_*` 发生；现场手写 `region / DIE_MAX` 是缺陷。
- PBA↔PAA 只在 FTL↔FC 边界转换；FC 层不认 PBA，FTL 业务层不手写 PAA 位运算。
- 方向相反的转换（例如 `pba_with_page`）必须用构造函数，不用掩码拼装。

<a id="s2-5" name="s2-5"></a>

### 2.5 介质布局版本与自动格式化

介质格式（块位置、记录格式、字段语义）会随设计变化。若固件不认识旧介质，直接启动会在旧数据上分配 Free Pool 里的**未擦块**——allocator 不做擦除（“Free Pool 保证已擦除”是隐式前提）⇒ 新数据 AND 旧数据 = **静默损坏**。因此：

- **版本组成**：单 die = `FTL_MEDIA_LAYOUT_VERSION_BASE`；多 die = `0x80000000 | CRC32([die 数][逐 die ch/ce/lun]) & 0x7FFFFFFF`（bit31 恒 1，保证与单 die 小版本号不相撞）。拓扑变化（哪怕 die 数相同）⇒ 版本不符。实现见 `ftl_media_layout_version`。
- **写入位置**：Checkpoint Header 与目录检查点页两处；两处独立校验，任一不符即该记录作废。
- **触发判据（唯一、自终止）**：只有“空片 / 版本不符”才需要格式化；读到当前版本 CP 则不格式化；**CP 读不通必须拒绝格式化并返回错误**——一次瞬时读错不能变成整片擦除。
- **执行**：两阶段——先把当前坏块图（工厂标记 + CP 快照并集）追加成一条 BBT record 并置 `FORMAT_IN_PROGRESS`（失败则**不擦用户块**），再擦除 BBT 池之外的全部块（擦失败标 BAD），随后再落一次 BBT 把新 BAD 并入。`FORMAT_IN_PROGRESS` **保持置位**，直到 initial Checkpoint **读回成功**才清除；格式化的提交点是 CP 落盘，不是擦除结束。窗口内任一步复位/掉电，下次开机按“继续格式化”处理，不会把“有 BBT、无 CP”判成损坏介质而拒绝启动。
- **format --verify**：从头识别坏块——清空 allocator 池，清空非 BBT 池的旧 BAD 集（BBT 池保留本轮 `FORMAT_IN_PROGRESS` record），对所有非 BBT 池块**只做擦除**：擦除成功即判为好块。结束打印 `old_bad/recovered/new_bad`。不做“写图样 → 读回比对”：open-card 需要不依赖数据通路的稳定判据，写/读体检只覆盖单 plane 顺序写，测不到运行期 pair 写路径；编程/读失败由运行期写重试 + 读恢复/标坏兜底。单遍筛片可能恢复边缘块，运行期由 Spare/OP 兜底。
- **执行时机**：启动编排中、实例初始化之后、Free Pool 回填之前。
- **判据不是“结构体字节数变没变”**，而是“老固件的介质在新固件下会不会被误读/误用”。例如 OP/Spare 池改为按 plane 预留时结构体布局没变，但预留块集合变了 ⇒ 必须升版本。
- **版本值**：当前单 die 版本 = **17**（v17 增加 CP Header 的全局 `barrier_wal`）；多 die 版本 = bit31 + topology hash。版本演进表只在 revision history 维护；本文只保留当前值与判据。

---

<a id="s3" name="s3"></a>

## 3. 模块设计

> 支撑摘要：P1~P6（模块地图见下）。

> **本节模板**：每个模块按「背景与需求 → 职责与边界 → 结构与不变量 → 流程 →
> 失败语义 → 设计取舍 → 常量与阈值」组织。背景写“没有它会怎样”，
> 不是“它实现了什么”。失败语义按「瞬态背压 / 永久失败 / 正常分支」分组，
> 并给出对应的流程位置。

**模块地图**：

| 模块 | 章节 | 支撑摘要 |
| --- | --- | --- |
| Host 提交 / 组 / pending | §3.1 | P5 |
| 完成派发面 | §3.2 | P5 |
| 页打包写缓冲 | §3.3 | P2 |
| Service / 后台调度 | §3.4 | P5 |
| L2P cache | §3.5 | P1、P2 |
| 元数据目录 | §3.6 | P1、P3 |
| Journal | §3.7 | P2、P3、P6 |
| Checkpoint | §3.8 | P3 |
| 分配器 / BST / Super Block | §3.9 | P4 |
| 坏块表 | §3.10 | P4 |
| 磨损计数持久化 / 静态 WL | §3.11 | P4 |
| GC / 迁移 | §3.12 | P4 |
| 读恢复 | §3.13 | P4 |
| 引导与掉电恢复 | §3.14 | P3、P6 |
| FTL↔FC 接口 | §3.15 | P2、P5 |
| cache 序列 | §3.16 | P2、P5 |
| 观测性 | 并入 §3.4 | P5 |


<a id="s3-1" name="s3-1"></a>

### 3.1 Host 提交 / group / pending

#### 3.1.1 背景与需求

一条 host 请求可能覆盖很多连续 LBA（USB MSC 一个 16 KiB 传输段 = 32 个 LBA；CLI 可一次写 8 个 LBA）。
FTL 不能把它当成一条 NAND 命令：

- 读要按 L2P 映射分组：连续 LBA 可能落在不同页/plane；
- 写要按 wbuf 窗口攒页，一个窗口最多 8 个 LBA；
- 子操作异步完成，完成顺序与提交顺序无关；
- 上层只想要**一次**完成通知，而不是每个子操作一次；
- 资源不足时要能“待入账”，下轮继续，而不是丢请求或阻塞主循环。

完成组（completion group）+ 待处理表（pending）+ 归属位图（owner bitmap） 就是为这五件事存在的。

#### 3.1.2 职责与边界

- **做**：参数/LBA 校验、完成组分配、`ftl_host_group_drain` 循环、`host_group_subop_issue` 读写拆分、
 pending 槽登记、组完成聚合（`next==total && outstanding==0`）、待入账项管理。
- **不做**：不建 FC 命令链（§3.15）；不决定 L2P 映射（§3.5）；不执行搬移/恢复（§3.12/§3.13）。
- **上游**：HIL（USB MSC / CLI）经 `ssd_controller_submit` 进入；**下游**：L2P cache、wbuf、allocator、FC 接口。

#### 3.1.3 结构与不变量

本节行话（子操作 / 待处理槽 / 窗口 / 序列（run））见 [`../glossary.md`](../glossary.md)；D4 是内部决策编号。

**`ftl_io_req_s`**（`ftl_type.h`）：`lba`（uint64）、`buffer`、`count`、
- `complete_flag` / `status_out`：组完成通知；
- `on_complete` / `ctx`：组完成回调；
- `count`：**连续 LBA 数**；
plane 配对由 FTL 内部决定，不暴露 `pages`。

**`pend_group_s`**（32 项）：

| 字段 | 含义 |
|---|---|
| `used` / `op` | 组占用 / READ 或 WRITE |
| `lba` / `buffer` | host 起始 LBA / 基缓冲 |
| `next` / `total` | 已下发到的 LBA 偏移 / 总 LBA 数（uint32，可达 868,352） |
| `cmd_remaining` | 同一 host 命令在本请求之后还剩的 LBA 数（0 = 命令末尾；只用于 END 落点） |
| `outstanding` | 已下发、未完成的子操作数 |
| `stalls` | 连续无进展 drain 轮数（上限 8） |
| `aggregate_status` | 粘性错误：任一子操作失败即非 OK |
| `complete_flag` / `status_out` / `on_complete` / `on_complete_ctx` | 完成通知 |

**`pend_req_s`**（32 项）：

| 字段 | 含义 |
|---|---|
| `used` / `command_id` | 槽占用 / FC 命令 id；待入账时 = `FTL_PENDING_CMD_NONE` |
| `owners` | 贡献本子操作的组位掩码（bit gi） |
| `op` | READ / WRITE / READ_RECOVERY / WRITE_CONFIRM / READ_CACHE / WRITE_CACHE |
| `n_cw` / `cw_bitmap` | 搬运的 CW 数 / 写页的有效 CW 位图 |
| `lba` | 子操作起始**全局** LBA；写页打包时是窗口基址 |
| `buffer` | 读的写回地址；写页打包恒 NULL（数据在 wbuf） |
| `new_pba` / `new_pba1` | 新分配的 plane0/plane1 页 PBA |
| `cache_role` | cache program 序列中的页角色（NONE = 其他写） |
| `cache_gen` | 所属写序列代号；与 `cache_stream.seq.gen` 不一致 ⇒ 迟到完成，不得确认映射 |
| `retry_count` | 写失败后已重试次数（透明重试） |
| `park_ms` | 待入账超时预算起点（内部字段，外部不要读） |

⚠ **两套表的分工**：`pend_req_s` 是「命令 → 组」的追踪表（完成派发据此找组）；
`cache_stream.seq.wr` 是「已编程页 → FAIL_CACHE 结论」的 FIFO（早回执后，命令完成 ≠
页结论，页的最终成败由下一命令的 FAILC 给出，见 §3.16.5）。同一页会同时出现在两处，
但两者回答的问题不同：前者回答「这个组还差几次完成」，后者回答「这一页的映射能不能确认」。

**不变量**：

1. **读写必须显式带 `op`**。不能用 `buffer != NULL` 判别：写请求的 buffer 是数据源，
 对写恒非空；用 buffer 判别会让写分支成死代码。
2. **一条 host 请求 = 一个组**；完成通知只在 `next==total && outstanding==0` 时触发一次。
3. **写页可能由多个组拼成**：`owners` 记录贡献组，完成时逐组递减 outstanding。
4. **待入账项不与 FC 命令挂钩**：`command_id = NONE`，防止命令 id 复用后误撞。
5. **组进度按 LBA 偏移计**，不是“子操作序号”：一个子操作最多消费 8 个 LBA，
 消费几个由 `host_group_subop_issue` 现场决定。

**关键参数**：组表与 pending 表各 32 项（`FTL_PENDING_MAX` / `FTL_GROUP_MAX`）；脱钩哨兵 `FTL_PENDING_CMD_NONE`；drain 连续 8 轮无进展判卡死（`FTL_DRAIN_STALL_MAX`）；一页 8 个 LBA（`FTL_LBA_PER_PAIR`）；映射空间 LBA 上限 868,352（`FTL_LBA_MAX`）。

#### 3.1.4 流程（提交）

```text
host 读入口 / write
 ① 校验：LBA 范围 / count ≠ 0 / buffer 非空
    失败 → 立即 FTL_ERROR；无数据影响
 ② pend_group_alloc：建组、填通知字段与 total
    组槽满 → FTL_ERROR（隐式背压），host 自行重试
 ③ 循环（直到 next == total）：
    host_group_subop_issue 按读/写分支消费 1..8 个 LBA
    ├─ 成功：pending 槽登记 → 提交命令 → outstanding++
    ├─ FTL_AGAIN：保留 next，本轮结束、下轮重试
    └─ 连续 8 轮无进展：弃未下发子操作、组报 IO_ERROR；
       已下发子操作照常完成
 ④ 命令完成：outstanding--，粘 aggregate_status
 ⑤ next == total && outstanding == 0 → 通知一次
    （写 status_out、置 complete_flag、调 on_complete，最后释放组）
```

要点：提交侧只负责「把子操作交出去」，完成侧只负责「把组收齐」；两者靠 pending 表 +
组号连接，提交路径**不同步等待**任何 NAND 完成。

```mermaid
sequenceDiagram
    autonumber
    participant H as Host / HIL
    participant C as controller
    participant G as 完成组 / pending
    participant S as 子操作拆分
    participant W as wbuf / L2P
    participant F as FC / NAND
    H->>C: submit read / write
    C->>G: 建组（total / 通知字段）
    loop next < total
        G->>S: 下一轮 drain
        alt 读
            S->>W: wbuf 命中或 l2p_read
        else 写
            S->>W: wbuf APPEND
        end
        W->>F: 提交子操作命令
        F-->>G: 完成回调 outstanding--
    end
    G-->>H: next==total && outstanding==0 通知一次
```

**读图要点**：提交与完成解耦；组只收一次通知；无进展由 stall 预算退出。

#### 3.1.5 流程（读子操作）

```text
host_group_subop_issue(read) 对每个 LBA：
 ① wbuf 命中 → 直接从 wbuf 拷出，消费 1 个 LBA
 ② 否则 l2p_read(global_lba)
    - FTL_AGAIN（region 未驻留）→ l2p_defer 由在飞判据派生；
      停止本子操作，下轮重试
    - FTL_OK + INVALID（未映射）→ 零填充，消费 1 个 LBA
    - FTL_OK + PBA → 按 (physical plane, page) 分组
 ③ 页变化 / plane 变化 → 收缩子操作范围
 ④ 校验 PBA：
    - 非法 PBA / plane 与 LBA 低 3 位不一致
      → FTL_ERROR，组 IO_ERROR；错误页数据不得交给 host
 ⑤ 建命令：
    - pending 满 / FC 池满 / SQ 满
      → FTL_AGAIN，保留位置，下轮重试
 ⑥ NAND 读完成：
    - 读成败看全错误位（UNC/CRC/RAID → DATA_ERROR，
      META → META_ERROR），不能只看 NAND_FAIL
    - 读失败 → 脱钩托管给 RR；不递减 outstanding；
      恢复成功拷回，失败 IO_ERROR
    - desc 链短于请求 → 立即 IO_ERROR；尾部缓冲不得交给 host
```

`l2p_defer` 的作用：**确实有** region 加载/写回命令在飞时是“有进展”，不能计入 `stalls`；
否则一次正常的随机读会吃掉 8 轮预算，被误判成卡死。

⚠ **判据必须是「在飞命令」，不是「我刚才想加载」**（主流判据：进展 = 已提交命令的完成，
见 `fc_nand_design.md §6.2` 的队列/完成模型；请求无资源时进 allocation/retry 队列、其它工作照跑，
`docs/reference/README.md` 的 Cosmos+ `request_schedule/allocation.c` / SPDK FTL）。
`l2p_load_start` 会因**无空闲行**或**提交被拒**而失败并返回 false，此时没有加载在飞；
若仍宣称"在飞"，`ftl_host_group_drain` 的 stall 检测永久失效 ⇒ 组永不结束 ⇒ cache 序列永不关闭 ⇒
序列准入控制持续拒绝后台提交 ⇒ 脏行排不出去（形成环形等待）。
因此 `l2p_defer` 一律由 L2P 在飞判据（`inflight.load || inflight.flush`）派生；
「序列收尾」这类进展由后台进度的 `seq_closing` 表达，不借 L2P 的 `l2p_defer`。

**cache 读序列（选读）**：`ftl_host_group_drain` 在下发普通子操作前先尝试
`ftl_cache_read_try`——命中时整窗按 `45h/46h/47h` 批量提交；窗口只是资源边界，
序列可跨窗口、跨 host 命令保持。开序列条件（顺序流检测、pair 对齐、两 plane 物理
连续）、lookahead、128 pair 单段上限、准入控制与 D4、放弃语义**全部见 §3.16.4**。
本节只保留与提交/pending 相关的两点：序列打开期间后台提交被准入控制（非所有者被拒置
`break_requested`）；序列状态在设备级 `ftl->dev->cache_stream.seq`。

#### 3.1.6 流程（写子操作）

写路径不在 `host_group_subop_issue` 里建 NAND 命令，而是交给 wbuf（§3.3）：

```text
host_group_subop_issue(write)：
 ① wb_handle(APPEND)：
    - 窗口变化 → 先 flush 旧窗口；flush 背压 → FTL_AGAIN，
      本子操作不消费
    - occupied / owners 置位；页满 → 尽力 flush；
      flush 失败不影响已受理
 ② wbuf flush：
    - 分配不到页 → 释放命令槽 + FTL_AGAIN + 紧急 GC；
      数据仍在 wbuf
    - 命令池 / pending / SQ 满 → FTL_AGAIN；归还页对，缓冲保留
    - 建链 / 填数据失败 → FTL_ERROR / 上抛；归还页对，不重试
 ③ NAND program：
    - 失败 → 关 SB + 标坏；L2P 不动，自动回滚旧数据
    - page0 屏障未满足 → 回退页对 + FTL_AGAIN
    - cache program 批次失败 → 关 SB；整批不确认映射；
      已完成成员 IO_ERROR，在飞成员等各自完成回调
 ④ 掉电 / TRIM：
    - 中途掉电 → wbuf 是 RAM，未提交页丢失；
      这些写尚未 acked，属容忍窗口
    - TRIM 清空 / 复位 → DROP/RESET 结算 owners；
      未落盘写丢弃
```

真正的 NAND 写、pending 登记、L2P/Journal 确认都在 `wb_handle` 与完成路径里。

wbuf 写 **page0** 时按 full pair 写（缺失 plane 补零、映射仍按原 CW 位图），保证同 SB
的 page>0 写屏障与恢复 page0 捷径成立。**cache 写序列**也会自己打开新块并写 page0
（`own_page0`）：它靠有序管线保证 page0 失败会中止其后所有页，不依赖「page0 成功后才写
page>0」的提交点屏障；成功结算时记 `page0_programmed`（§3.16.5）。

#### 3.1.7 流程（组完成与脱钩态）

```text
pend_group_complete_subop_multi(owners, status)
 ├─ 每个贡献组：aggregate_status 粘错误；outstanding--
 └─ 每组：used && next==total && outstanding==0
  ⇒ 写 status_out、置 complete_flag、调 on_complete
  ⇒ 最后才 used=0（回调可能重入 submit 再申请组）

失败/脱钩：
 · 读 NAND 失败 → PENDING_OP_READ_RECOVERY：托管给 RR；
   恢复成功拷回，失败 IO_ERROR
 · 写成功但 L2P 未就绪 → PENDING_OP_WRITE_CONFIRM：待入账；
   下一轮 confirm 补齐
```

两种**脱钩态**（FC 命令已释放、组 `outstanding` 不递减；两者都复用 pending 表，但语义不同）：

| 脱钩态 | 触发 | 语义 | 谁推进 |
|---|---|---|---|
| `PENDING_OP_READ_RECOVERY` | 读 NAND 失败 | **错误恢复**：子操作托管给 RR job；恢复成功则拷回，失败则 IO_ERROR | `rr_handle`（§3.13） |
| `PENDING_OP_WRITE_CONFIRM` | 写 NAND 成功、L2P region 未就绪 | **待入账（deferred write completion）**：映射入账延后到 region 就绪 | `ftl_confirm_service`（每轮的**写确认结算**步） |

⚠ `PENDING_OP_READ_RECOVERY` 属于错误恢复，不是「待入账」——复用同一张表只是为了不重复建队列；
两者的推进者和超时语义都不同。脱钩项的 `command_id = NONE`、组 `outstanding` 不递减，
收尾时由各自的推进者统一结算。

**WRITE_CONFIRM 的超时预算是「无进展时长」而不是「待入账时长」**（支路 (a)）：
写完成路径在依赖**确实有待推进的工作**时刷新 `park_ms`——
`ftl_confirm_progress_is_pending`：L2P region 加载在飞 / region 写回在飞 / Journal 页写在飞 /
Journal 换块擦除待做（`need_erase`，此时 `phase` 仍是 IDLE）/ Journal 待刷条目；
全都没有时不刷新，`FTL_GROUP_DRAIN_TIMEOUT_MS`（100 ms）到期按 IO_ERROR 结算。这样后台拥塞（CP 提交被准入控制、Journal 擦除排队）不会把**有限**的
等待变成 host 写失败，而结构性卡死仍然有界。

#### 3.1.8 失败语义

失败分支已并入 §3.1.4~§3.1.7 的对应步骤；本节不再单列表格。

#### 3.1.9 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.1.10 FLUSH / TRIM（相邻控制面命令）

**FLUSH 语义边界**（`ftl_flush_begin/step`）：把 wbuf、L2P 脏 region、Journal 刷到 NAND，
**不是** NVMe barrier——返回时不保证已产生新的 Checkpoint；掉电后仍靠“上一个 CP + Journal
回放”恢复。USB 侧 FLUSH 走异步 job（不在 SCSI 回调里自旋），并有 1 s 墙钟上限做
best-effort 完成，避免主机永远等不到 CSW。FLUSH 在既有实现上按 die 逐一
`ftl_flush_begin/step`：一份全局 FTL 状态的 wbuf / L2P 归属 / Journal 分散在各
die 后端，必须全部落定才回执。解除映射（TRIM）同样是异步 job（`ftl_trim_begin/step`）：
Controller 每轮按 **die 段**推进，L2P region 未就绪或 Journal 容量不足时返
`FTL_AGAIN`，由下一轮 service 继续；host 写确认 / TRIM / cache 撤销 / GC-WL
迁移的 L2P WAL 一律落归属 die 的 Journal，F10 擦除屏障覆盖全部归属 die 的 Journal。

#### 3.1.11 设计取舍

选择：HIL 一次受理整条 host 请求，FTL 建一个完成组；组内按 **die-major page
run** 下发子操作，FTL 用 pending + 背压收敛资源。主要替代：HIL 按 LUN 切子请求
并聚合两级状态。差异：32 项固定表、8 轮 stall 预算、页打包归属位图；
HIL 不再持有子请求计数。完整论证见架构文档 §9.8。

---



<a id="s3-2" name="s3-2"></a>

### 3.2 完成派发面

#### 3.2.1 背景与需求

FTL 的命令是异步的：提交命令返回后，命令在 FC/NAND 里执行，完成后从
**全局 CQ** 出来。FTL 必须回答三个问题：

1. 这条完成对应**哪条命令的私有状态**？
2. 完成后该调用**哪个服务函数**？
3. 这条命令属于**哪个 FTL 实例**？

三个问题的答案来自三张表，而不是靠“命令类型猜”：

| 问题 | 表 | 键 |
|---|---|---|
| 私有状态 | 完成表 | `command_id` |
| 服务函数 | 完成回调表 | `request.op` |
| 归属实例 | 实例归属表 | compact die |

**关键事实：`completion` 里没有 ch/ce/lun，也不携带 op；派发用到
`command_id / status`（另有 `desc_id / param` 供数据路径与诊断）。** 实例坐标在
`fc_cmd_s::config` 里；完成服务函数选择器（op）和私有 ctx 在 FTL request 表里。
完成派发用 `command_id` 取回命令与 request，再按 `cmd->config.{ch,ce,lun}` 归属、
按 `request.op` 选服务函数。
命令在完成回调返回前一直有效（由 release 归属保证）。

```mermaid
flowchart LR
 subgraph "FC / NAND"
  CMD["cmd: config.ch/ce/lun"]
  COMP["completion: command_id, status"]
 end

 subgraph "FTL 完成派发面 ftl_op"
  LOOKUP["按 ID 取命令"]
  CTX["request 表: command_id → {ctx, op}"]
  CB["完成回调表: request.op → fn"]
  ROUTE["chcelun_2_die → 实例归属表[die] → ftl"]
  FN["fn(ftl, completion, ctx)"]
 end

 COMP --> LOOKUP
 LOOKUP --> CMD
 COMP --> CTX
 COMP --> CB
 CMD --> ROUTE
 CTX --> FN
 CB --> FN
 ROUTE --> FN
```

**读图要点**：三张表分工：完成表/实例归属/op 回调；cmd_id 直接索引；op 选择服务函数。

#### 3.2.2 职责与边界

**做**：完成表登记/回收、实例归属、op 完成服务函数分派、同步等待唤醒、派发深度守卫。
**不做**：不建 FC 命令链（§3.15）、不决定 L2P 映射（§3.5）、不执行各 job 的状态机。
**上游**：FC 完成队列；**下游**：各模块的完成服务函数（host IO / Journal / L2P / CP / Metadata / BBT / Migrate / RR）。

#### 3.2.3 结构与不变量

| 结构 | 内容 | 生命周期 / 初始化 |
|---|---|---|
| `完成表[FC_COMMAND_POOL_DEPTH]` | `command_id → {ctx, op}`，按命令池槽位直接索引；`ctx` 可为 NULL | 完成表初始化清空；每条在飞命令登记，完成时 take 清项 |
| `实例归属表[FTL_DIE_MAX]` | compact die → `ftl_ctx_s *` | `main.c` 在**逐实例 boot 之前** `ftl_op_route_set`；`NULL` = 未设置 / 稀疏空洞 |
| 完成回调表（容量 `FTL_OP_COUNT`） | `request.op → 完成服务函数` | C99 designated initializer；每个非 `FTL_OP_NONE` 槽都必须有实现 |

归属访问器：

- 实例归属：完成派发用，按命令自身的物理坐标查；
- 归属自检：boot 自检，校验实例归属表与拓扑表的 die 往返一致；
- 全局 region 归属：全局 region → 归属实例。

`ftl_sync_waiter_s` 是 `FTL_OP_SYNC_WAIT` 的 ctx，由同步原语放在**自己栈上**：

```c
typedef struct
{
 WORD    cmd_id;  /* 等待的 cmd_id */
 BOOL    done;    /* 服务函数置 true */
 fc_cmd_status_s completion; /* 服务函数保存的完整 completion */
} ftl_sync_waiter_s;
```

**不变量：**

1. **先摘表项再回调。** `ftl_op_drain` 用 command_id 直接索引 request 表，取 `{ctx, op}`
 后立即清项再回调；服务函数可以在自己的回调里重新登记/释放表项，不会踩到本项。
2. **一个 command_id 一条表项。** `command_id` 是 request 表下标 ⇒ 天然唯一；
 登记 request 命中已有 pending 项时覆盖并 `LOGW`（旧项只可能来自未观测完成）。
3. **按命令自身的 `cmd->config.{ch,ce,lun}` 归属**，不是按“谁在 drain”。
 单线程顺序主循环下，实例 A 的 drain 遇到实例 B 的完成是正常事件。
4. **`request.op` 是服务函数选择器，不是“命令类型”。** 同步命令带 `FTL_OP_SYNC_WAIT`；
 只有改成异步 job 的功能站点才使用自己的功能 op ID。
5. **服务函数不得自旋完成泵。** `ftl_sync_submit_wait` 入口有
 `ASSERT(ftl_op_is_in_dispatch == false)`；服务函数只能提交命令或改状态，推进留给
 下一轮后端服务。

**命令 release 归属：**

| 路径 | 谁 release |
|---|---|
| 提交命令 / 批量提交返回非 `FTL_OK` | 调用者（命令未提交） |
| request 缺失 / op 非法 | `ftl_op_drain` |
| `FTL_OP_HOST_IO` / 各异步 job 正常完成 | 对应服务函数 |
| `FTL_OP_SYNC_WAIT` 成功 | 调用者：`ftl_sync_submit_wait` 返回后读数据再 release |
| `FTL_OP_SYNC_WAIT` 超时后的迟到完成 | `ftl_op_drain`（missing-request 分支） |

**关键参数**：request 表按 command_id 直接索引，容量 = FC 命令池 64（`FTL_OP_REQ_TABLE_SIZE`）；每项 `ftl_op_req_s` 8 B（4 B ctx + 1 B op + 1 B pending + 2 B 对齐）；`FTL_OP_COUNT` 个完成回调表项；同步自旋预算 100,000 轮（`L2P_SYNC_GUARD_MAX`）。

#### 3.2.4 流程（提交）

入口：`ftl_op_submit` / `ftl_op_submit_batch`。

```mermaid
sequenceDiagram
    autonumber
    participant C as 调用者
    participant O as ftl_op
    participant R as request 表
    participant F as FC
    C->>O: 提交命令(cmd, op, ctx)
    O->>O: 序列准入控制(cmd, op)
    alt 拒绝
        O-->>C: FTL_AGAIN（命令未提交）
    else 放行
        O->>R: 登记 request(cmd_id, op, ctx)
        alt cmd_id 越界
            O-->>C: FTL_ERROR（命令未提交）
        else 登记成功
            O->>F: 提交命令
            alt 提交失败
                O->>R: 移除 request
                O-->>C: FTL_AGAIN（命令未提交）
            else 提交成功
                O-->>C: FTL_OK（完成稍后从 CQ 回来）
            end
        end
    end
```

**读图要点**：失败回滚表项；command_id 唯一。

逐步说明：

1. **序列准入控制** 序列准入控制：cache 序列 `active || draining` 期间，只允许
 所有者提交；被挡住返回 `FTL_AGAIN`。前台/同步/恢复类提交会置
 `seq.break_requested`，后台元数据只等待、不请求断点（见 §3.16.5）。
2. **登记 request**：每个在飞命令都登记 request；ctx == NULL
 （host IO / cache padding）也登记，只是没有私有状态。op 范围与 op/ctx 配对是
 **前置条件**：违反即编程错误，debug 由 ASSERT 停机；运行期唯一的失败是
 `cmd_id` 越界（池外命令指针）。CQE 与 FC 命令对象都不携带 op。
3. **提交**：提交到 FC。登记必须早于提交——提交后完成可能立刻被下一轮 drain
 处理，那时 request 还没登记就会丢完成。
4. **失败回滚**：提交到 FC 失败只移除 request，返回 `FTL_AGAIN`；
 **不 release 命令**。调用者保留命令，下轮重试或自行 release。

**批量提交** 批量提交：

- 先对**全部**命令过序列准入控制；任一被挡 ⇒ `FTL_AGAIN`，一条都不提交；
- 再逐条登记 request；任一登记失败 ⇒ 回滚已登记项，返回 `FTL_ERROR`；
- `fc_submit_batch` 保证整批原子性；失败 ⇒ 回滚全部 ctx，`QUEUE_FULL` 返回
 `FTL_AGAIN`，其余返回 `FTL_ERROR`；
- 失败时命令仍归调用者。

**失败/背压**

- 序列准入控制拒绝 → `FTL_AGAIN`，未提交；命令由调用者 release。
- request 登记失败（cmd_id 越界）→ `FTL_ERROR`，未提交；op/ctx 配对违反是编程错误，debug 由 ASSERT 停机。
- FC SQ 满 / 提交失败 → 回滚 request；`QUEUE_FULL` → `FTL_AGAIN`，命令由调用者 release。

#### 3.2.5 流程（完成）

入口：`ftl_op_drain` 循环 `fc_poll_completion`，每条完成的派发直接在循环体内完成
（无独立函数边界）。

```mermaid
sequenceDiagram
    autonumber
    participant Q as FC CQ
    participant D as ftl_op_drain
    participant R as 完成表 / request
    participant S as 实例归属 / 服务函数
    loop 每条 CQ 完成
        Q->>D: completion
        D->>R: 按 command_id 取命令与表项
        alt missing request
            D->>D: release + LOGE（迟到 / 孤儿）
        else 已登记
            D->>R: 清项，取 ctx / op
            alt op 无回调
                D->>D: release + LOGE（orphan op）
            else 有回调
                D->>S: 按 cmd->config.ch/ce/lun 归属
                D->>S: fn(ftl, completion, ctx)
            end
        end
    end
```

**读图要点**：先摘表项再回调；按命令自身坐标归属；服务函数不自旋。

关键点：

1. **先取命令对象**：按 ID 取命令。公共壳已断言
 command id 在池内，恒返回非空；实例坐标从 `cmd->config` 读，而不是从 `completion` 读。
2. **取 request**：用 command_id 直接索引 request 表，取 `{ctx, op}` 后立即清项；
 `pending == false` = 迟到/孤儿完成（超时已摘项），只 release 命令。
3. **ctx 语义**：每条在飞命令都有 request（host IO 的 ctx 为 NULL）；要求 ctx 的 op
 在登记 request 登记时由 ASSERT 拒绝 NULL，因此 drain 不做“缺 ctx”分支。
4. **归属**：实例归属。
 内部经 `chcelun_2_die` 查 `实例归属表[die]`；稀疏拓扑的空洞返回 NULL。
 归属表由 `main.c` 在逐实例 boot 之前设好；NULL 属编程错误，具体后果由服务函数决定
 （部分服务函数与实例无关，只用 ctx）。
5. **深度计数**：`派发深度++` 包住服务函数（含其内部嵌套派发），
 `ftl_op_is_in_dispatch` 供同步等待器拒绝嵌套泵。深度不会溢出——每层都要消费一条命令。
6. **release 归属**：合法回调不在这里 release；由 §3.2.3 的归属表决定。

**失败/背压**

- request 表项缺失（迟到/孤儿）→ `LOGE` + 丢弃，不回调；命令由 drain release。
- op 非法 / 完成回调表为空 → `LOGE` + 丢弃；命令由 drain release。
- 归属表项为 NULL → 编程错误；回调按自身约定处理（实例无关回调只用 ctx），命令由对应服务函数 release。

#### 3.2.6 流程（同步等待）

同步等待器不在完成派发模块，而在同步原语内部。

```mermaid
sequenceDiagram
 participant Caller
    autonumber
 participant SW as ftl_sync_submit_wait
 participant FC as FC / NAND
 participant OP as ftl_op / CQ

 Caller->>SW: cmd
 SW->>OP: 提交命令(cmd, FTL_OP_SYNC_WAIT, &waiter)
 OP->>FC: 提交到 FC(cmd)
 loop 直到 waiter.done 或超时
  SW->>FC: fc_service
  SW->>OP: ftl_op_drain
 end
 FC-->>OP: completion(command_id, status)
 OP->>SW: ftl_sync_wait_op_callback: waiter.done = true
 SW-->>Caller: status_out
 Note over SW: 成功后调用者读 cmd 数据，再 release
```

**读图要点**：同步命令带 SYNC_WAIT；调用者等待；超时后的迟到完成由 drain 释放。

- waiter 在调用者**栈上**；提交命令把 `&waiter` 登记为 ctx。
- 入口断言 `ftl_op_is_in_dispatch == false`，禁止嵌套泵。
- 自旋体是 `fc_service` + `ftl_op_drain`；非目标完成由 drain 按各自 request.op 正常派发。
- 超时：移除 request 后返回错误。之后迟到的完成在 drain 里
 看到 `pending == false`，走 missing-request 分支，只 release 命令，不解引用已失效的栈。
- `ftl_sync_wait_op_callback` **不 release**：调用者要在 wait 返回后读 `ftl_cmd_read_data`
 等命令数据，提前释放会悬垂。

**失败/背压**

- 同步等待超时 → 清 request 表项，返回错误；迟到完成走 missing-request 分支，命令由调用者/drain release。
- 服务函数里调同步等待 → `ASSERT(ftl_op_is_in_dispatch == false)`，debug 停机。

#### 3.2.7 失败语义

失败分支已并入 §3.2.4~§3.2.6 的对应步骤；本节不再单列表格。

#### 3.2.8 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.2.9 设计取舍

选择：command_id 旁表 + 全局完成队列 + op 服务函数。主要替代：按命令类型猜或每队列回调。
差异：request 表按 cmd_id 索引、先摘表项再回调、拦截嵌套完成泵。完整论证见架构文档 §9.9。

---



<a id="s3-3" name="s3-3"></a>

### 3.3 页打包写缓冲

#### 3.3.1 背景与需求

CW 级映射下，一次 512 B 写只覆盖一个 CW；而 NAND 按**页**编程（4 CW，双 plane 共 8 CW）。
如果每个子操作都分配一对新页，利用率只有 12.5%~50%：

```text
一次 512B 写 ⇒ 分配 plane0 的 4 个 CW 槽，只用 1 个 ⇒ 75% 浪费
plane0/plane1 各写 1 个 CW ⇒ 一对页只用 2/8 ⇒ 75% 浪费
```

页打包写缓冲把**同一 pair 窗口**内的多次 host 写攒成一页，窗口填满/切换/显式 flush/
空闲时一次编程；两 plane 都有数据就走 multi-plane。页内利用率回到 100%，写指针按页推进。

#### 3.3.2 职责与边界

**实现位置**：wbuf 是独立子模块，只通过事件接口（`wb_handle`）对外：攒入、编程、丢弃、复位、空闲刷写，以及命中/读查询。主流程只调用接口，不碰内部结构。

- **做**：按窗口累积 CW（`slot = plane*CW_NUM + cw`）、记录占用位图与贡献组、切换窗口时
 flush、空闲 flush、页满尽力 flush、构造一条页写命令。
- **不做**：不决定 L2P 更新（完成路径做，§3.1）；不分配块（调用 allocator，§3.9）；
 不做 GC（分配失败时起紧急 GC，§3.12）。
- **读路径**也用它：未 flush 的窗口数据还在 wbuf，读要先从这里拿（§3.1）。
- **对外接口**：`wb_has_lba` / `wb_read`（读路径，命中即拷贝）；
 `wb_handle` 的 `WBUF_TRIGGER_APPEND` / `WBUF_TRIGGER_FLUSH` /
 `WBUF_TRIGGER_MAYBE_FLUSH_IDLE`（正常写、显式 flush、空闲 flush）、
 `WBUF_TRIGGER_DROP`（TRIM 丢弃单槽）与 `WBUF_TRIGGER_RESET`（介质被擦净后整体作废）。
 ⚠ 缓冲的**内部不变量**（清空窗口 ⇒ 结算 `owners`）由 `WBUF_TRIGGER_DROP` /
 `WBUF_TRIGGER_RESET` 在模块内收口，**不**由调用者手工维护。

#### 3.3.3 结构与不变量

| 字段 | 含义 |
|---|---|
| `data[8][512]` | 4 KiB 页镜像；slot = `plane*CW_NUM + cw` |
| `occupied` | 8 位；bit i = 槽 i 有数据 |
| `open` | 1 = 正持有某窗口 |
| `base` | 窗口基址（低 3 位清零） |
| `owners` | bit gi = 组 gi 贡献过本页 |
| `flushed_pages` / `drop_count` / `error` | 单调观测计数 / 最近一次失败归因 |
| `alloc_fail_ms` | 连续取不到页对的起始时刻（0 = 本期未失败）；超 `WBUF_ALLOC_STALL_TIMEOUT_MS` 按 `FTL_ERROR` 结算 |
| `alloc` / `pending` / `migrate` | 窄指针（init 绑定；无端口结构体） |

**不变量**：

1. `slot` 编码与 LBA 低 3 位同构（plane 位 + CW 位），不另立坐标；位图里的位一律由
 CW 位构造构造（与全仓所有 CW 位图同一构造器，C9），
 `ftl_lba_pair_slot` 只用作 `data[]` 的**数组下标**（不是位）。
2. **只有提交成功后才清 wbuf**：提交失败（命令池/描述符池满）保留数据，下轮重试。
3. **一页可能由多个组拼成**：`owners` 必须逐组记录，完成时逐组递减；
 每个贡献组对该窗口**至多一次** append（`host_group_subop_issue` 把 `n` 夹到窗口边界）。
4. **窗口切换先 flush**：不同窗口的 LBA 不能混进同一页。
5. **页满尽力 flush**：失败不回滚已受理的写，留给后续 flush/空闲 flush。
6. **`occupied` 清空 ⟺ `owners` 必须结算**：窗口被丢弃（TRIM 清空 / 介质擦净复位）时，
 必须对贡献组按对应状态码逐组递减在飞数（TRIM ⇒ OK，复位 ⇒ IO_ERROR）；只清 `owners`
 会让那些组的在飞数永不归零、host 写组挂死。该不变量由 `WBUF_TRIGGER_DROP` /
 `WBUF_TRIGGER_RESET` 在模块内收口（§3.14：不变量不得靠外部模块手工维护）。
7. **取数函数必须匹配 `data[]` 布局**：wbuf 的 `data[]` 是 **plane-major pair 镜像**
 （slot = `plane*CW_NUM + cw`），页写必须用按 CW 写数据。
 按 CW 写数据的契约是**单页镜像**（mirror / GC / WL：两个 plane 共用
 `cw*512` 偏移）；误用它会让 plane1 的 4 个 CW 复制 plane0 的前 2KB，表现为
 host 大文件“每 4KB 的后 2KB 重复前 2KB”。
 ⚠ 回归判据不能用 CLI 的 `wr/rd` 固定 pattern（每 2KB 相同，缺陷不可见），
 必须用每 2KB 互不相同的数据（见 `docs/guides/usb_msc_verify.md` USB-V05）。

**关键参数**：一页 8 个 LBA（`FTL_LBA_PER_PAIR`），wbuf 数据 8 × 512 = 4096 B；`occupied` 是 8 位 flat 位图，`owners` 是 32 位组位图（`FTL_GROUP_MAX` = 32）。

#### 3.3.4 流程

```mermaid
flowchart TD
 A["wb_handle APPEND lba, data"] --> B{"窗口 base 相同"}
 B -- "否" --> C["wb_handle FLUSH 旧窗口"]
 C --> D["打开新窗口 base"]
 B -- "是" --> D
 D --> E["逐 CW 拷进 data slot occupied 置位 bit, owners 置位 gi group-outstanding 加一"]
 E --> F{"occupied 等于 0xFF"}
 F -- "是" --> G["wb_handle FLUSH 尽力"]
 F -- "否" --> H["返回"]
 G --> H
```

**读图要点**：flush 失败保留缓冲；页满只是尽力提交。

**`WBUF_TRIGGER_FLUSH`**（资源获取顺序：先做**不占资源**的余量检查，再取页对；
命令/desc/buffer 由 `ftl_async_write_pair_cmd` 在页对之后分配，失败由统一出口归还页对）：

```text
① host 预算检查 ftl_fc_host_budget_ok（不足 ⇒ FTL_AGAIN；此时未占用任何资源）
② pending 表余量检查（pend_slot_count >= FTL_PENDING_MAX ⇒ FTL_AGAIN）
③ 成对分配(ALC_SUPER_ALLOC_HOT, pba)
  失败 ⇒ mig_gc_request_urgent + FTL_AGAIN（未占用资源）
④ page0 异步写屏障：本页覆盖的 plane 中 page>0 且该 plane 的 page0 未完成
  ⇒ alc_super_open_rewind_pair + FTL_AGAIN
⑤ nplanes = ftl_cw_bitmap_plane_count(occupied)；n_cw = ftl_cw_bitmap_popcount(occupied)
  page0 ⇒ 缺失 plane 补零、write_bitmap = FTL_CACHE_FULL_CW
⑥ ftl_async_write_pair_cmd：命令头 + ftl_cmd_build_ppa_pair_cw + 按 CW 写数据（pair_major=true）
  （plane-major pair 镜像）；命令/desc/buffer 在此分配（失败 ⇒ 错误出口）
⑦ pend_alloc：逐字段填 owners / op / n_cw / cw_bitmap / lba / new_pba*；pend_validate
⑧ 提交命令(FTL_OP_HOST_IO)（失败 ⇒ pend_remove + 错误出口）
⑨ 提交成功后才清 wbuf（open=false / occupied=0 / owners=0）；打一行 LOGD 观测

错误出口（④~⑧ 任一失败，H8 的唯一 goto 出口）：
  fc_command_release（cmd 非空时）+ alc_super_open_rewind_pair（归还那对页）
  缓冲原样保留 ⇒ 下轮重试
```

⚠ 取到页对后**任何**失败都必须 `alc_super_open_rewind_pair` 归还：命令从未提交 ⇒ 页从未被编程，
归还是安全的；不归还则每次重试白烧 2 页，表现为**容量无声流失**。

**空闲 flush**：`WBUF_TRIGGER_MAYBE_FLUSH_IDLE` 在每 die 后端服务的 wbuf 空闲 flush 步检查“是否还有写组
指向当前窗口”；没有就 flush，确保 host 收尾不会无限等待。

```mermaid
sequenceDiagram
    autonumber
    participant G as host 组
    participant W as wbuf
    participant A as allocator
    participant F as FC
    participant P as pending / 完成
    G->>W: APPEND（窗口内 CW）
    W->>W: 窗口满 / 切换 / 显式 FLUSH
    W->>A: 成对分配 HOT
    A-->>W: PBA pair
    W->>F: 建链 + 按 CW 写数据
    W->>P: 登记 pending（owners / new_pba）
    W->>F: 提交命令
    F-->>P: 完成
    P-->>G: 逐组递减 / 组完成
```

**读图要点**：资源顺序是不占资源检查→取页对→建链；提交成功才清 wbuf；失败保留数据。

**失败/背压**

- 分配不到页 → 释放命令槽 + `FTL_AGAIN` + 紧急 GC；数据仍在 wbuf，下轮重试。
- 命令池满 → `FTL_AGAIN`（尚未取页对）。
- pending 表满 → `FTL_AGAIN` + 归还页对。
- 命令提交失败（SQ 满）→ 先摘 pending，再归还页对 + `FTL_AGAIN`。
- 建链 / 填数据失败 → `FTL_ERROR` / 原样上抛 + 归还页对；缓冲保留，但永久错误不再重试。
- PROGRAM 失败 → 关 SB + 标坏；L2P 不动，自动回滚旧数据。
- TRIM 清空窗口 / 介质擦净复位 → `WBUF_TRIGGER_DROP` / `WBUF_TRIGGER_RESET` 结算 `owners`；未落盘写被丢弃（TRIM 无映射变更；复位按写失败收尾）。
- 中途掉电 → wbuf 是 RAM，丢失未提交页；这些 host 写尚未 acked，属容忍窗口。

#### 3.3.5 失败语义

失败分支已并入 §3.3.4 流程的对应步骤；本节不再单列表格。

#### 3.3.6 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.3.7 设计取舍

选择：同窗口页打包。主要替代：SLC 缓存（SLC cache） / 写合并（write coalescing）（本介质 SLC，不适用）。
差异：8-CW 窗口 + 归属位图聚合。完整论证见架构文档 §9.10。

---



<a id="s3-4" name="s3-4"></a>

### 3.4 FTL service 与请求调度

#### 3.4.1 背景与需求

FTL 是单线程 superloop：没有 RTOS 任务，没有抢占。每转一圈它必须同时做三件事：

1. **推进 NAND**：FC 的命令引擎与完成队列是全局的，每轮只能推一次；
2. **服务 host IO**：补发未下发的子操作，处理待入账的写确认；
3. **跑后台**：Journal 刷页、L2P 写回、CP、GC、WL、BBT 持久化、读恢复。

如果后台按“每轮全跑”实现，host 忙时会被拖慢；如果后台完全让路，GC 不推进，Free Pool
耗尽后写会永久失败。于是需要一份**确定性的前台保护规则**：按负载分档，给每档固定的
任务集合与配额。

**先记住这个模型，本节其余内容都是它的推论**：

> **所有任务调用（task invocation）都是“提交一步就返回”。** 任务函数被调一次，只做一件事——把一条命令
> 挂到 FC 队列 / 推进状态机一步，然后立刻返回。真正的耗时（tNAND 读、写、擦）发生在
> **下一轮**或**完成回调**里。

由此得到两个直接结论：

- **“配额”按 token bucket 记。** 一次任务调用通常 = 一条命令 ≈ 1 个 unit；每负载档位每
 `L2P_FLUSH_INTERVAL_MS`（10 ms）补 `grant_units` 个 credit（IDLE/NORMAL 4、BUSY 1），
 credit 不足即截断；上限 `grant_units × BG_TOKEN_CAP_TICKS`。L2P 一次任务调用的具体
 条数由模块内负载档位表（`L2P_FLUSH_MAX_*`）再收一层。
- **确定性保护 = 负载档位掩码 + 固定 token 补充速率。** 每秒后台量不再随主循环频率漂移；
 单轮墙钟兜底（`BG_ROUND_HARD_LIMIT_US`，只在任务之间检查、不能抢占）仍保留，只防
 某个任务调用异常膨胀。

#### 3.4.2 术语

本节行话（任务调用 / 负载档位 / 工作量配额 / 强制任务 / 任务表顺序）见
[`../glossary.md`](../glossary.md)。

#### 3.4.3 职责与边界

- **`ftl_service_pump`**（设备级，每轮一次）：`fc_service` ≤ 4 次 + 完成表抽干。
- **每 die 后端服务**（`ftl_service`，每轮每后端一次）：按执行序：
 **元数据候选池重算**（元数据 job）→ **写确认结算**（`ftl_confirm_service`）→
 **cache 序列确认**（`ftl_cache_write_confirm_step`）→ **host 补发快路径**
 （`ftl_sched_run_host`）→ **序列收尾**（`ftl_cache_seq_idle_check` /
 `ftl_cache_seq_close_step`）→ **flush 备副本重试**（L2P flush 续跑）→
 **wbuf 空闲 flush**。
- **全局派发**（`ftl_service_dispatch_all`，每轮一次，生产主循环在逐 die service
 之后调用）：所有 die 的 READ → 所有 die 的 WRITE → 每 die 后台 job →
 `ftl_cp_device_step`（全局检查点纪元（checkpoint epoch））→ 设备级 L2P flush item 回收/派发。
 ⚠ 全局派发模式下 `ftl_service` 内部**不再**调 `ftl_sched_dispatch`；UT / boot
 早期仍走 per-die 入口。
- **`ftl_sched.c/h`**：同一模块承载调度器与后台策略——
 - **调度器**：work item 池 + `FTL_SCHED_PRIO_E` 仲裁 + L2P load/flush credit + host 组派发；
 - **后台策略步**：后台任务表（按 `ftl_bg_job_e` 下标）+ 负载档位配额表（按 `BG_LEVEL_NUM`）
 + 后台任务表的初始化 / 负载档位选择 / token 补充三个入口；
 只提交 job，不直接执行模块 handle。
- **GC / WL / predict 的求值节拍**在 migrate handle 内自持，不单列成任务。
- **不做**：不实现各后台任务（各模块的 `*_handle`）。

#### 3.4.4 结构与不变量

`bg_task_s`：`units`（工作量单位）/ `must_run`（不受准入控制、不占配额）/ `gated`
（提交前检查 `l2p_flush_due`）。
`ftl_sched_bg_s`：`tasks` / `task_count` / `cfg`（本轮负载档位配置，策略步起点发布） /
`level`（本轮负载档位） / `credits`（token bucket 余额，由 `ftl_sched_bg_refill` 在 timer
任务里补充；强制任务不占）。实际执行由同一 `ftl_sched_dispatch` 按 `FTL_SCHED_PRIO_E`
完成（§3.4.10）。
`bg_level_cfg_s`：每个 token interval 的 credit 配额（`grant_units`） / 配额任务位集合
（`task_mask`，位号 = `ftl_bg_job_e`）。

⚠ **任务表顺序 = 执行序 = 优先级**：`bg_task_s` 没有 `priority` 字段——`ftl_bg_job_e` 的枚举序
（= 任务表下标）已是优先级坐标，再加一个平行数字就是第二套坐标。
配额任务掩码 = `1U << job`；L2P flush 用 `gated` 标出。加任务 = 在枚举与任务表
各加一项 + 视需要加入配额任务全集 + 同步对应负载档位的 `task_mask`，并确认 `grant_units`
足够容纳新任务（credit 不够会被截掉）。表项数由 `_Static_assert` 在编译期锁死为
`FTL_BG_JOB_NUM`（不等即编译失败，避免越界写 `tasks[]` / 漏装载）。

**强制任务的归纳判据（6 项同一条）**：**有前台请求或在飞 job 正在等它**——不跑就死锁或
host 挂起。逐项理由见下表“语义”列，不必逐个记。

**10 项任务**（任务位 = `1U << FTL_BG_JOB_*`；任务表顺序 = 执行序 = 优先级）。只列配额任务的 credit 成本（强制任务不占 credit）：

| 任务表顺序 | 任务 | 类型 | 配额（units） | 语义 |
|---:|---|---|---:|---|
| 0 | Checkpoint 推进 | 强制任务 | — | 在飞 CP 跨负载档位走完 |
| 1 | RR 推进 | 强制任务 | — | `rr_handle`：host 读在等结果 |
| 2 | 搬移推进 + 求值 | 强制任务 | — | `mig_handle`：推进在飞 job；自持 GC 10 ms / WL 5 s / predict 1 s（仅 IDLE，BUSY 不评估） |
| 3 | 元数据目录 | 强制任务 | — | `md_handle`：压缩请求由前台置位，不推进即永久瞬态重试（FTL_AGAIN） |
| 4 | Journal 预擦 | 强制任务 | — | 新环形块没擦不能写 |
| 5 | 紧急 CP | 强制任务 | — | Journal ≥95% 每轮响应 |
| 6 | L2P flush | 配额 | 1 | L2P 推进；条数上界由模块内负载档位表决定 |
| 7 | Journal 刷页 | 配额 | 1 | BUSY 负载档位被掩掉 |
| 8 | BBT 持久化 | 配额 | 1 | `bbt_handle`：攒批写（磨损计数随 CP） |
| 9 | CP 触发 | 配额 | 1 | T1/T2/T3 定时触发 |

**负载档位**：

| 负载档位 | 条件（`ftl_sched_bg_level_select`） | 每 10 ms credit | 允许的配额任务 |
|---|---|---:|---|
| IDLE | `pending == 0 && queued == 0` | 4 | 任务表顺序 6..9 全开 |
| NORMAL | 非 IDLE，且 `pending <= FTL_PENDING_MAX/2` 且 `queued == 0` | 4 | 任务表顺序 6..9 全开 |
| BUSY | `pending > FTL_PENDING_MAX/2` 或 `queued != 0` | 1 | **仅任务表顺序 6（L2P flush）** |

（`pending` = 待下发子操作数 `pend_slot_count`；`queued` = 未完成组数
`pend_group_count`；`FTL_PENDING_MAX = 32`，故分界当前为 16。**判据写表达式不写数字**：
池尺寸一改，写死的数就错了。）

**不变量**：

1. **pump 每轮只调一次**：NAND 引擎与完成表是全局单份，逐实例调用会重复消耗配额。
2. **每个 die 后端都要调 `ftl_service`**：漏一个，它的 Journal/CP/BBT/GC 永不推进。
3. **强制任务不受准入控制、不占 credit**：它们是防死锁/防 host 挂起的动作。
4. **确定性保护靠“负载档位掩码 + 固定 token 补充速率”**，不靠每轮 `elapsed` 计时（理由见 §3.4.1）。
5. **时钟缺失退化**：`time_us` 缺失或恒 0 ⇒ 墙钟兜底失效（credit 仍生效，任务照常按
 credit 截断）；防刷屏靠各任务内部单飞行/事件门。
 ⚠ 本板 `ssd_platform_register` **拒绝** `time_us == NULL` ⇒ 该分支在本板**不可达**、
 从未被运行验证（见 `known_open_items.md`）。
6. **`bg_suspend` 最先 return**：全片擦除后 RAM 状态已陈旧，任何后台写都是往干净芯片倒垃圾。
 判定收在 `ftl_sched_dispatch` 的后台策略步首行（早于必跑任务）。

**关键参数**：NAND 提交预算每轮 4（`NAND_SUBMIT_BUDGET`）；L2P flush 每轮 NORMAL/BUSY 4/1（`L2P_FLUSH_MAX_NORMAL` / `L2P_FLUSH_MAX_BUSY`）；GC 求值 10 ms、无收益退避 5 s、RR 巡检 1 s；后台任务 10 个（`FTL_BG_JOB_NUM`），单轮墙钟上限 4 ms（`BG_ROUND_HARD_LIMIT_US`）；负载档位配额 IDLE/NORMAL/BUSY = 4/4/1。

#### 3.4.5 流程（一轮走查：host 正在连续写）

> 本节描述**提交**动作；`ftl_sched` 的后台策略步只把任务提交为 scheduler job，真正调用
> `cp_handle/md_handle/...` 的是同一轮的 `ftl_sched_dispatch`（任务表顺序不变，§3.4.10）。

把上面的规则跑一遍，数字取典型值，只为说明形状：

```text
前提：host 连续写，pending = 20 ⇒ pending > FTL_PENDING_MAX/2（=16）⇒ 本轮负载档位 = BUSY
  cfg = { grant_units = 1, task_mask = (1U << FTL_BG_JOB_L2P_FLUSH) }

① 必跑任务（强制任务，任务表顺序 0..5，全部执行，不计配额）
 cp_handle(ADVANCE)  → 在飞 CP 推进一步（没有在飞则空操作）
 rr_handle     → 读恢复：无待恢复页则空操作
 mig_handle    → 在飞 GC/WL 推进一步（BUSY 档不发起新的求值）
 md_handle     → 目录压缩（有 compact_wanted 才动）
 jrn_handle(ERASE_ONLY) → 新环形块没擦过就补一次擦
 cp_handle(EMERGENCY)  → journal 未到 95% 则空操作
 ⇒ 最坏 6 次任务调用，每次只提交 ≤1 条命令

② 配额任务（按任务表顺序 + token credit；另有 4 ms 墙钟兜底）
 credits = 1
 任务表顺序 6 L2P flush : 掩码允许、units = 1 ≤ 1 → 执行
      L2P 推进按负载档位触发 ≤ L2P_FLUSH_MAX_BUSY(1) 条写回
      credits -= 1 ⇒ 0
 任务表顺序 7 Journal : 掩码不含 → 跳过
 任务表顺序 8 BBT  : 掩码不含 → 跳过
 任务表顺序 9 CP 触发 : 掩码不含 → 跳过
 ⇒ 本轮实际发生：最多 6 次强制任务调用（多数是空操作）+ 1 条 L2P 写回命令
```

对照 **IDLE** 档（host 空闲）：`grant_units = 4`、四项配额任务全开 ⇒ L2P 写回、
Journal 刷页、BBT、CP 触发各执行一次，credit 用尽即截断；单轮墙钟超过 4 ms 也会兜底截断。
host 空闲时后台跑满。

**BUSY 档为什么只留 L2P 写回**：写回是**释放 L2P 缓存行**的唯一途径——它是写路径的
依赖项，不是“可选优化”。其余三项（Journal 刷页 / BBT / CP 触发）停在 BUSY 不会让 host
卡住：Journal 页满时 `jrn_append` 自己会起刷页（§3.1.4），BBT 攒批、CP 有紧急水位兜底。

#### 3.4.6 流程（主循环）

```mermaid
flowchart TB
 subgraph "ftl_service_pump（每轮一次）"
  P1["fc_service x 最多 4 次"] --> P2["ftl_op_drain"]
 end
 subgraph "每 die 后端 ftl_service"
  S1["ftl_confirm_service"] --> S2["ftl_sched_run_host"]
  S2 --> S3["序列收尾 / L2P flush 续跑 / wbuf idle flush"]
  S3 --> S9["本 die 服务结束"]
 end
 subgraph "ftl_service_dispatch_all（主循环，每轮一次）"
  D1["所有 die READ → 所有 die WRITE"] --> D2["每 die 后台 job（任务表顺序）"]
  D2 --> D3["ftl_cp_device_step（全局 CP epoch）"]
  D3 --> D4["设备级 L2P flush item 回收/派发"]
 end
 P2 --> S1
 S9 --> D1
```

**读图要点**：pump 每轮一次；逐 die 后端 service；全局派发在主循环单独一步。
per-die `ftl_sched_dispatch` 只保留给 boot 早期 / UT（全局派发模式下 `ftl_service`
内部不再调它）。

#### 3.4.7 流程（关键步骤）

1. 主循环按生产 `ssd_runtime_pump` 的顺序：先全局泵（NAND + 完成表），再逐 die 后端
   服务，最后全局派发（host 阶段 → CP 设备步 → L2P flush item）。
2. 负载档位选择：`inflight = pend_slot_count + pend_group_count`；0 → IDLE；
 `pending > FTL_PENDING_MAX/2` 或 `queued != 0` → BUSY；否则 NORMAL。
3. 先跑必跑任务：按任务表顺序跑所有 `must_run`，无条件、不计配额。
4. 再跑配额任务：按任务表顺序扫；**本负载档位掩码允许且配额够**才跑（每次扣 `units`）；
 单轮墙钟超过 `BG_ROUND_HARD_LIMIT_US`（4 ms）即兜底截断（不抢占）。
5. 每个任务调用只提交一步/一条命令，真正的推进在下一轮或完成回调里。
6. 本轮提交的后台 job 由 `ftl_sched_dispatch` 按 `FTL_SCHED_PRIO_E` 执行；后台策略步
 不再直接调用模块 handle。详见 §3.4.10。

**失败/背压**

- 某任务提交被背压 → 任务调用保留状态，下轮重试；后台变慢，不影响正确性。
- 强制任务自身卡死 → 心跳日志（job phase/age）暴露；由各 job 的 stall 上限中止。
- 时钟缺失 → 墙钟兜底失效（配额仍生效）；靠内部事件门防刷屏。
- `bg_suspend` 置位 → host 仍派发；后台 job / L2P flush 在调度内跳过；只能复位恢复。

#### 3.4.8 与相邻章节的关系（读本节前先看这三条）

| 相邻章节 | 关系 |
|---|---|
| **§3.1.5 读子操作 / `l2p_defer`** | 前台 `ftl_host_group_drain`（由 `ftl_sched_run_host` 驱动）能否推进，取决于 L2P region 是否驻留；`l2p_defer` 是它给 drain 的“有进展”信号。⚠ 该信号**必须由在飞命令派生**（L2P 在飞判据），否则 drain 永不判卡死、host 组永不结束，本节的后台任务会被序列准入控制长期挡住（形成环形等待） |
| **§3.2 完成派发面（`ftl_op`）** | 序列准入控制决定**后台提交能否成功**：cache 序列 `active/draining` 期间只放行所有者；被拒的任务调用返回 FTL_AGAIN，本轮白跑、下轮重试 |
| **§3.3 页打包写缓冲（wbuf）** | `WBUF_TRIGGER_MAYBE_FLUSH_IDLE` 属于 wbuf 空闲 flush 步（host IO 收尾），不在本节的**后台调度**步；它是“没有写组会再 append 时就把缓冲编掉”的确定性动作 |

#### 3.4.9 失败语义

失败分支已并入 §3.4.5~§3.4.7 的对应步骤；本节不再单列表格。

#### 3.4.10 流程（请求调度器：调度策略）

**定位**：FTL 与 FC 之间的请求/资源仲裁层。HIL host 请求 → 设备唯一的 `ftl_sched_s` →
`ftl_cmd_lease_claim` → FC。调度器的后台策略步只决定“本轮提交哪些后台 job”，同一调度器
决定执行顺序、准入与完成回收；FC 资源池（已定稿的 BG/CRIT 两类）负责跨 die 的共享资源上限。

**对象与状态**（设备一份）：

- `ftl_work_item_s`：`region` / `group` / `job` / `bg_job` / `prefetch` / `dep_mask` /
 `class_id` / `state` / `die` / `magic`；静态池 `FTL_SCHED_MAX_WORK = 256`，其中
 **前 `FTL_DIE_MAX × FTL_BG_JOB_NUM` 个槽按 die 永久预留给后台 job**，不参与普通
 item 分配（`sched_item_free` 从预留区之后取）。
- `ftl_work_state_e`：`FREE / READY / WAIT_DEP / INFLIGHT`。FREE item 的 `class_id` 是
 上次使用的残留 —— **所有遍历必须先判 `state`**，否则会把已释放的 item 再释放一次。
- `FTL_SCHED_PRIO_E`：唯一顺序表
 `HOST_READ → HOST_WRITE → BG_BASE + job（ftl_bg_job_e 任务表顺序）→ L2P_FLUSH`。
 `class_id` 只做账本/观测，**不表达优先级**。
- L2P load / flush item 在登记时写入 **归属 die**（`l2p_region_owner_die`）；
  reap / dispatch 按 item 的 `die` 取后端。每个 die 的后台执行槽是
 `items[die * FTL_BG_JOB_NUM + job]`。

**调度策略**：

1. **一轮顺序**：`ftl_sched_host_kick`（提交快路径，只推进本组）/
 `ftl_sched_run_host`（服务循环，读组先于写组批量派发）。全局派发入口
 `ftl_sched_dispatch_all` 的顺序是：所有 die 的 READ → 所有 die 的 WRITE →
 每 die 后台 job（任务表顺序）→ `ftl_cp_device_step` → 设备级 L2P flush item 回收/派发。
 per-die 入口 `ftl_sched_dispatch` 仍供 boot 早期 / UT 使用，顺序相同但只覆盖
 本 die。后台 job 使用预留 item，不再每轮分配/释放。
2. **host 写准入**：`ftl_sched_host_write_is_admitted` 在 CMT dirty ≥ 75% 或 free <
 `FREE_POOL_EMERGENCY` 时拒绝新 host 写；HIL 用 `USB_MSC_SLOT_WAIT_MUTEX` 暂缓并下轮重试，读不经过
 该判据。host item 上限 32，其中读组保留 4 个槽（写最多 28）。
3. **L2P load**：demand 与预取分别 8 / 2 个 credit；预取不占 demand 保底。flush 触发的
 “CMT 合并加载”（line 不在、CMT 脏）也走同一 demand 登记与 credit，不允许绕开。
4. **L2P flush**：CP 把 dirty region 登记为 item（活动上限 64，超额由 CP 下轮继续）；
 `ftl_sched_dispatch` 的 L2P flush 阶段按 `L2P_FLUSH_MAX_NORMAL` 配额启动；撞 metadata slot 时
 转 `FTL_WORK_WAIT_DEP`（`FTL_WORK_DEP_MD_SLOT`），由 metadata 空闲唤醒。
5. **双副本预留**：写回起点一次预留主/备两个命令槽；备副本提交被 cache 序列准入控制拒绝时，
 命令保留在 `line->flush_pending_cmd` 且 `flush_backup_deferred = true`，由
 L2P flush 续跑每轮重试；只有硬失败才作废整对。
6. **CP/metadata 保底**：FC 定稿不改，FTL 侧在 L2P flush 预检与 demand load 分配前留出
 `FTL_FC_CP_{CMD,DESC,BUFS}_HEADROOM = 2/8/8`，避免把 CP 的最后一个命令/页资源吃光。
7. **统一完成口**：`ftl_op_drain` 在模块完成回调返回后调用
 `ftl_sched_note_completion`，回收 host/flush item 并唤醒等待 `FTL_WORK_DEP_MD_SLOT` 的 item；模块数据面仍先执行。
8. **`bg_suspend`**：host 仍派发；后台策略的选档 / 提交 / 执行三步跳过，但设备级
 检查点纪元（checkpoint epoch） 步与已登记的 L2P flush item 仍派发。

**不变量**：

- **单一申请口**：FTL 命令只经 `ftl_cmd_lease_claim` → `fc_command_alloc_class`；
 desc/buffer 随命令 chain 释放。
- **单一释放漏斗**：所有普通 item 的 `state = FREE` 都经 `sched_item_release`，它同时维护 host / flush item 计数；
 所有普通 item 的 `state = FREE` 都经过它。
- **启动期**：`sched.items == NULL` 是合法状态（boot 早于 `ftl_sched_init` 的完成钩子必须
 静默返回）；之后 `sched_items_is_valid` 校验 items 必须指向设备唯一的静态池
 （设备唯一的静态池）。
- **请求按归属 die 归类**：L2P load / flush item 携带登记时的归属 die，续跑 / reap /
 dispatch 都按该 die 取后端；`inflight.flush_pending[]` 按 die 分开计数。host 阶段在
 全局派发时按 READ→WRITE 跨 die 统一排序。

**验证状态**：调度器统计的 begin/reap/complete 闭合与上板结果见 `docs/guides/testing_guide.md`；已知残余是随机读下同 region 反复驱逐/重载的延迟抖动（无错误）。

#### 3.4.11 设计取舍

选择：主循环 + 请求调度器 + 固定分档配额 + 强制任务。主要替代：每轮全跑 / 时间片 / 连续带宽调节。
差异：10 项任务表、三级负载固定配额。完整论证见架构文档 §9.11。

#### 3.4.12 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

<a id="s3-5" name="s3-5"></a>

### 3.5 L2P Cache

#### 3.5.1 背景与需求

L2P 全表 4 MiB，片上 SRAM 只能拿出约 128 KiB 做缓存。没有 cache，**每一次** LBA 访问
都要先读一页 NAND 取映射——读放大不可接受，写路径也要先读后改。

Cache 带来三个新问题，模块必须正面回答：

1. **未命中怎么办**：同步等 NAND 会钉住整个完成泵；本仓选择**异步加载**——
 起一条读命令、返回 `FTL_AGAIN`、调用者下轮重试。
2. **脏行什么时候写回**：写回是整页 2 KiB（region 粒度），不能就地覆盖；只能追加到
 日志块（§3.6）。写回在后台做，前台不感知。
3. **工作集远大于 cache 怎么办**：全盘随机访问时 miss 率接近 100%，驱逐→写回→加载
 反复，称为抖动（thrashing）。需要检测并降级，把 NAND 带宽让给前台。

#### 3.5.2 职责与边界

- **做**：64 行 cache、CLOCK 替换、三态读/写、异步载入/写回、全局 region 脏位图、
 thrashing 检测、归属解析（**每 die 一份 L2P 缓存**）、**顺序读触发的下一 region
 预取**（best-effort，不制造写回）。
- **不做**：不决定 region 页落在哪个物理位置（§3.6）；不写 Journal（§3.7）；
 不决定 Checkpoint 时机（§3.8）。
- **归属模型**：L2P 缓存数组，每个 die 一份；region 用**全局**
  region 编号作键，任何访问都先经 `l2p_region_owner_die` 解析到归属 die 的
  `l2p_owner_s {die, metadata_dir, alloc, topo, journal, sched}`。同一 region 的
  load / flush 只在 L2P 缓存中进行，不存在跨副本分叉。
- **后台入口**：L2P 推进只处理本归属 die 的 DIRTY 行；
 负载档位→`max_kick` 的 `static const` 表在模块内，`thrashing` 降级也在模块内判定。
 同步逃生口 `*_sync` 自己用 drain deadline，不经过本入口。

#### 3.5.3 结构与不变量

`l2p_cache_line_s`：

| 字段 | 大小 | 含义 |
|---|---:|---|
| `entries[512]` | 2 KiB | region 的 512 条 PBA |
| `tag.region_id` | 4 B | **全局** region 编号（`l2p_tag_s`） |
| `tag.state` | 1 B | INVALID / CLEAN / DIRTY / FLUSHING / LOADING（`l2p_tag_s`） |
| `tag.access_count` | 2 B | CLOCK 访问计数（`l2p_tag_s`） |
| `fresh` | 1 B | 本次加载正是为当前访问而起；首次触碰不计命中 |
| `load_fail_count` | 1 B | 同一 region 连续加载失败次数（`L2P_LOAD_RETRY_MAX = 3`） |
| `degraded` | 1 B | 最近一次加载在重试耗尽后降级为“全未映射”；cache 级 `region_degraded_bitmap` 是权威（行驱逐后仍保留） |
| `flush_pba[2]` | 8 B | 双副本写回的两个槽（0=主 / 1=备），一次 pair 预留 |
| `flush_issued` / `flush_done` | 各 1 B | 已提交 / 已完成副数（串行：先主后备） |
| `flush_fail` | 1 B | 任一副本失败 ⇒ 不提交 Directory |
| `flush_backup_deferred` | 1 B | 备副本已建链、提交被准入控制，等 resume |
| `flush_pending_cmd` | 指针 | 写回起点预留的备副本命令 |
| `load_pba` | 4 B | 在飞/最近一次加载的 PBA |
| `load_use_backup` | 1 B | 本次加载读的是备份副本（成功即交换主备） |
| `prefetch` | 1 B | 本行由顺序读预取发起；完成时 fresh=0，首次 host 命中计 hit 并清标志 |

`l2p_cache_s`：

| 字段 | 含义 |
|---|---|
| `lines[64]` | 约 128 KiB |
| `clock_hand` | CLOCK 指针 |
| `stats.hit_count` / `stats.miss_count` | 开机累计（观测） |
| `thrash.window_access` / `thrash.window_miss` / `thrash.miss_pct` / `thrash.thrashing` | 窗口 miss 率 + 滞回 |
| `region_dirty_bitmap[]` | 本 L2P 缓存负责的 region 脏位（region 编号全局） |
| `inflight.load` / `inflight.flush` / `inflight.flush_pending[die]` | 在飞计数；`flush` 是写回背压闸门，`flush_pending` 按归属 die 计备副本待提交数 |
| `ch` / `ce` | 本 cache 所属 die 的物理坐标（每个 die 一份） |
| 归属解析 / `owner_ctx` | 全局 region → `l2p_owner_s`（die / metadata_dir / alloc / topo / journal / sched） |

**状态机**：

```mermaid
stateDiagram-v2
    state "INVALID" as INVALID
    state "LOADING" as LOADING
    state "CLEAN" as CLEAN
    state "DIRTY" as DIRTY
    state "FLUSHING" as FLUSHING
    [*] --> INVALID
    INVALID --> LOADING: miss 起异步读
    LOADING --> CLEAN: 加载完成
    CLEAN --> DIRTY: 写命中
    DIRTY --> FLUSHING: flush_kick
    FLUSHING --> CLEAN: 写成功
    FLUSHING --> DIRTY: 写失败
    CLEAN --> INVALID: 驱逐
    DIRTY --> DIRTY: 驱逐时触发一次 flush
```

**读图要点**：FLUSHING 可读不可写；LOADING 不可读写；驱逐 DIRTY 前先触发 flush。

**不变量**：

1. **同一 region 只有一行**。`find` 匹配 CLEAN/DIRTY/FLUSHING/LOADING，只排除 INVALID；
 否则 FLUSHING 窗口会为同一 region 再分配一行 ⇒ 两行分叉。
2. **FLUSHING 可读不可写**：entries 是有效快照，读照常命中；写会让“落盘的是旧快照、
 RAM 是新值”分叉 ⇒ 写一律 `FTL_AGAIN`。
3. **LOADING 不可读不可写**：entries 尚未有效。
4. **写路径两遍式**：先 `ready` 再 `write`；`write` 遇到未驻留的 region 只起加载、不写。
 一遍式会静默丢更新。
5. **`inflight.flush` 是共享 credit 池**：上限 4，防止写回把 FC 命令/缓冲池吃光。
6. **同步逃生口只许结构性同步上下文**：开机、CLI、`fl`、CP；服务函数禁止调用
 （`l2p_sync_pump` 有 `ftl_op_is_in_dispatch==0` 断言）。
7. **降级不是“合法未映射”**：连续 `L2P_LOAD_RETRY_MAX` 次加载失败（主备两份都读不出）
 后，行置 CLEAN + entries 全 INVALID + `degraded = 1`，并置 cache 级
 `region_degraded_bitmap`（行被驱逐/重载后仍能识别）。
 - **host 读**：`host_group_subop_issue` 在 `p == INVALID` 时查 降级 region 判据，
  命中返回 `FTL_ERROR`（主机看到读错误），不再静默零填；
 - **开机恢复**：Journal 回放 / `probe` 用 降级 region 判据 识别，
  走范围化恢复（保留块元数据快照，`bit=scoped`），不再回退 full metadata rebuild
  。
8. **映射区间写回遵守 WAL 次序**：行记录其映射更新依赖的 Journal 序号上界
 `dirty_seq`（= 更新后的 `sequence_counter`）；
 映射区间写回只有在 Journal 的
 **落盘水位** `persisted_seq ≥ dirty_seq` 时才提交映射区间页，否则返回 `FTL_AGAIN` 退让
 （计数 `stats.wal_defer_count`，`info` 的 `wd=`）。理由：掉电时若「映射区间页已落盘、Journal 页未落盘」，
 region 里的新映射会生效，而 `valid_count` 只有 CP 快照 + 存活回放的数字 ⇒ 计数偏低
 甚至为 0 ⇒ 悬垂映射（悬垂映射 mapping）、GC 按 `valid_cw==0` 误回收仍被 L2P 引用的块
 ⇒ 静默丢数据。同一条规则也保证 F4（`pfr_boot_apply_region_bitmap`）的
 「未置位区 NAND 页更旧」假设成立。
 ⚠ **例外：Journal 页写失败时闸门必须放行**。失败页的条目已随
 `page_buf` 清空而丢失，`persisted_seq` 永远覆盖不到那段序号；若继续退让，
 Checkpoint 的映射区间落盘被永久挡住，而清除失败标记（`write_fail_pending`）的唯一
 途径就是「CP 完成」⇒ 互相等待。此时 CP 本身就是恢复机制：它完成后快照全部 L2P
 并截断 Journal，CP 未提交时新写的映射区间页无人引用，不产生额外损失。

**关键参数**：cache 64 行（`L2P_CACHE_SIZE`），写回在飞上限 4（`L2P_FLUSH_MAX_INFLIGHT`）；抖动检测窗口 256、进入/退出 90%/70%（`L2P_THRASH_WINDOW` / `L2P_THRASH_ENTER_PCT` / `L2P_THRASH_EXIT_PCT`）；预取在飞上限 2（`L2P_PREFETCH_MAX_INFLIGHT`），顺序读门槛 2、提前 64 LBA（`FTL_SEQ_PREFETCH_MIN_RUN` / `FTL_SEQ_PREFETCH_AHEAD_LBAS`）；每 region 512 条（`L2P_ENTRIES_PER_REGION`）。

#### 3.5.4 流程（读路径）

```mermaid
flowchart TD
 A["l2p_read"] --> B["region 为 lba 512, idx 为 lba 模 512"]
 B --> C{"查找 region"}
 C -- "LOADING" --> D["返回 FTL_AGAIN"]
 C -- "CLEAN DIRTY FLUSHING" --> E["返回 entries idx fresh 不计命中"]
 C -- "未命中" --> F["miss 加一, note_access 1"]
 F --> G["CLOCK 选 victim"]
 G -- "无可驱逐" --> H["返回 FTL_AGAIN"]
 G -- "有" --> I["起异步加载 lookup 到 read page state 为 LOADING"]
 I --> J["返回 FTL_AGAIN"]
 J --> K["下轮重试"]
 D --> K
```

**读图要点**：miss 起异步加载；加载失败按未映射降级。

`ftl_l2p_op_callback` 收尾（`ctx = line`）：

- 成功：`ftl_cmd_read_data` 把整页 region 拷进 `entries`；state = CLEAN。
- 失败：entries 保持全 `NAND_PBA_INVALID`（= 该 region 全部未映射），state = **CLEAN**。
 这样后续访问走“未映射”路径，不会每次重试加载。
- 两者都置 `fresh=1`：下一次命中是本次访问的重试，不计 hit（保持 miss 率口径）。

**失败/背压**

- `FTL_AGAIN` → 加载中 / 背压 / 行在飞；调用者下轮重试，不是错误。
- 所有行在飞 → 驱逐返回 -1，调用者得到 `FTL_AGAIN`。
- `FTL_OK` + `NAND_PBA_INVALID` → **未映射**（合法结果）。
- `FTL_ERROR`（越界）→ 也回填 `INVALID`，调用者按未映射处理。
- 加载失败 → 行 CLEAN + 全 INVALID + `degraded=1`；该 region 视为全未映射。boot 恢复用降级 region 判据区分“合法未映射”与“读失败降级”；后者回退 full metadata rebuild。

#### 3.5.5 流程（写回）

```text
l2p_is_ready(lba) ── 未驻留则起加载、返回 false；命中不记账
l2p_write(lba, pba)
 ├─ 行未就绪（LOADING/FLUSHING）⇒ FTL_AGAIN，不改状态
 ├─ entries[idx] = pba；state = DIRTY；置全局 region 脏位
 └─ fresh? 消费 fresh : access++/hit++

l2p_flush_kick(line)
 ├─ 非 DIRTY / 已在 FLUSHING ⇒ 返回
 ├─ **WAL 闸门**：jrn_persisted_seq < line->dirty_seq 且**无 Journal 写失败**
 │ ⇒ stats.wal_defer_count++、返回 FTL_AGAIN（写失败时放行，见不变量 8 的例外）
 ├─ inflight.flush 达上限 ⇒ FTL_AGAIN
 ├─ md_slot_pair_append 取两槽（失败 ⇒ 行保持 DIRTY）
 ├─ 起异步写主副本；state = FLUSHING
 ├─ 主副本完成 ⇒ 串行提交备副本
 └─ 完成：两份都成功 ⇒ md_commit_region(MD_COMMIT_PAIR) + CLEAN + 清脏位
    任一失败 ⇒ 回 DIRTY，Directory 不登记
```

**CLOCK 驱逐**：

```text
① FLUSHING / LOADING → 跳过（在飞）
② DIRTY → 调用一次 flush_kick，跳过本行（不等写回）
③ INVALID → 直接占用
④ access_count > 0 → access_count--，下一行
⑤ access_count == 0 → 回收
⑥ 扫完一圈无可驱逐 → -1（调用者 FTL_AGAIN）
```

**失败/背压**

- 写回失败 → 行回 DIRTY；Directory 仍指旧位置，Journal 可恢复。

#### 3.5.6 流程（thrashing 检测与降级）

```text
每 256 次访问结算一次：miss_pct = window_miss * 100 / window_access
进入：>= 90%；退出：< 70%（滞回）
降级动作：停掉后台**主动** flush；脏行只由驱逐路径按需写回
```

持久性不受影响：L2P 更新在写完成路径里先入 Journal；Checkpoint 也会无条件 flush
快照内的脏 region。**刻意不做** 写穿（write-through）（整页追加模型下省不掉 load，反而放弃合并收益）。
**不做无条件预取**：只做顺序读触发、距 region 末尾 64 LBA 内的下一 region 预取；
`thrashing` / `flush.active` / `trim.active` / 资源不足 / 在飞 load 达 2 时停。
预取只驱逐 INVALID/CLEAN（遇 DIRTY 跳过，不触发写回），不计 miss/hit；预取行
第一次被 host 命中时才计 hit。

#### 3.5.7 失败语义

失败分支已并入 §3.5.4 / §3.5.5 的对应步骤；本节不再单列表格。

#### 3.5.8 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.5.9 设计取舍

选择：按需加载 + CLOCK + write-back (写回)。主要替代：LRU / 2Q / 直写。
差异：64 行、thrashing 滞回 90/70、加载失败按未映射处理。完整论证见架构文档 §9.5。

---



<a id="s3-6" name="s3-6"></a>

### 3.6 元数据目录

> **本节怎么读**：先看 §3.6.1 的背景（为什么位置会变、为什么需要 Directory），再看
> §3.6.3 的四个结构，然后按 §3.6.5 的写路径读一遍，最后看 §3.6.8 的回收/压缩状态机。
> `metadata.c` 的核心是**唯一的一层位置来源**：Directory 条目。`NAND_PBA_INVALID` =
> 从未写过（未映射），非 INVALID = region 页在日志块上的真实位置。

#### 3.6.1 背景与需求

L2P 表按 region 分片，每个 region 是一页（2 KiB）。如果所有 region 都固定在元数据区，
更新一个 region 就必须**就地重写**那一页——NAND 只能 1→0，二次编程 = 新数据 AND 旧数据
= 静默损坏。所以写过的 region 必须**追加**到新的位置。

于是产生两个问题：

1. **位置会变**：region 从固定页迁到日志块，再从日志块迁到另一个日志块。没有索引，
 每次 L2P 读都要全盘找。
2. **旧位置要回收**：日志块写满后要换块；旧块上的 region 全部搬走后才能擦。没有引用计数，
 擦掉仍被引用的块 = 映射永久丢失。

**Metadata Directory 就是“region → 当前位置”的索引**：
`(type, id) → PBA`。它自己也要持久化，否则重启后索引丢失；但索引不能自己指向自己，
所以它用**固定块池里的全量快照（目录检查点）**落盘。

#### 3.6.2 职责与边界

| 做 | 不做 |
|---|---|
| 固定元数据区布局（块号/池大小/记录页数/介质版本） | L2P cache 的替换策略（§3.5） |
| Directory 的查找/更新/落盘（目录检查点） | Journal 记录格式与回放（§3.7） |
| L2P 日志块的追加/提交/回收/压缩 | Checkpoint 的阶段编排（§3.8） |
| 通用元数据 record 池原语（`metadata_ring_*`） | 块分配（调用 `alc_op_alloc_log_block`，§3.9） |
| 元数据块判据判定 | 坏块内容判定（§3.10） |

**上游调用者**：

| 调用者 | 用的接口 |
|---|---|
| `l2p_cache.c` | `md_entry_find` / `md_slot_pair_append` / `md_commit_region`（Checkpoint 快照前的 Directory） |
| `checkpoint.c` | `metadata_ring_*`、`md_dir_ckpt_prepare` / `md_dir_ckpt_page_build` / `md_dir_ckpt_commit` |
| `bbt.c` | `metadata_ring_*`（固定块池） |
| `power_failure_recovery.c` | `md_load`、元数据块判据 |
| `ftl.c` | `md_handle`（后台 job） |

#### 3.6.3 结构与位置模型

| 对象 | 位置 | 谁写 | 读回含义 |
|---|---|---|---|
| **L2P region（未映射）** | Directory 条目 = `NAND_PBA_INVALID` | 无（`md_fixed_fill` 预登记） | 该 region 从未写过；不读 NAND |
| **L2P 日志块** | **固定预留区 46..93/plane** | `l2p_flush_kick` 追加 | 最新一份 region 页 |
| **目录检查点** | 固定池 0..31 | Directory 快照 job / CP | Directory 全量快照 |
| **Checkpoint** | 固定池 32..39 | CP job | L2P 水位 + 块元数据快照 + 磨损快照 |
| **BBT** | 固定池 40..41 | BBT job | 坏块位图 |
| **Journal** | 固定池 42..45 | Journal job | L2P 增量日志 |

两类写模型：

- **固定池（目录检查点/CP/BBT）**：record 池，块内轮转，先擦后写，最新有效胜；Journal 是页环形。
 每条 record 带单调 sequence；读 = 找“整条校验通过”中 sequence 最大者。
- **L2P 日志区（固定预留）**：一页一个 region 副本，只追加；每个 region 一次 flush
 写**主+备两页**（`L2P_REGION_COPIES = 2`，两份都成功才提交 Directory）；块满从固定区
 取下一块；旧块由 live 位图 归零后回收（擦后置 NONE）。未映射的 region 没有物理页，
 也没有"固定回退位置"。该区与目录检查点/CP/BBT/Journal 一样属于固定元数据，容量已扣除。

#### 3.6.4 结构与字段

**`md_entry_s`（7 B，packed）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `type` | 1 B | `METADATA_TYPE_L2P_REGION` / `METADATA_TYPE_JOURNAL` / `METADATA_TYPE_CHECKPOINT` / `METADATA_TYPE_BBT`（当前只写 `METADATA_TYPE_L2P_REGION`） |
| `id` | 2 B | L2P region_id；其他类型为 0 |
| `pba` | 4 B | 物理位置（PBA，自带 ch/ce/lun） |

> entry 存 **PBA** 而不是裸 PAA：Directory 不假设“元数据一定在本实例的 ch/ce 上”，
> 换多 die 布局时不需要改记录格式。

**`md_dir_ckpt_page_s`（恰好 2048 B）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `magic` | 4 B | `DIR_CKPT_MAGIC`（"ANDIR"） |
| `sequence` | 4 B | 同一份 Directory 的各 chunk 相同；单调递增 |
| `chunk_index` | 2 B | 0..`DIR_CKPT_PAGE_COUNT-1` |
| `chunk_count` | 2 B | 总页数（= `DIR_CKPT_PAGE_COUNT` = 16，8 主 + 8 备） |
| `entry_count` | 4 B | 本页有效 entry 数（≤ 256） |
| `layout_version` | 4 B | 介质版本；不符 ⇒ 本页作废 |
| `dirty_gen` | 4 B | 本页填充时刻的 Directory 代数（整条 record 要求 16 页全部相同） |
| `entries[256]` | 1792 B | 256 × 7 B |
| `padding` | 232 B | 补齐到一页（头 24 B） |

**`md_ring_s`（固定池几何）**

| 字段 | 含义 |
|---|---|
| `first_block` | 池首块（per-plane 块号） |
| `block_count` | 池块数（≥ 2；1 块的池换块会擦掉唯一有效 record） |
| `pages_per_record` | 一条 record 占几页；块尾不足一条的页不用 |
| `plane_mask` | 池实际使用的 plane 位图（镜像池 = 全部 plane） |

派生量：`records_per_block = PAGES_PER_BLOCK / pages_per_record`（floor）；
`total_records = block_count × records_per_block`。

**`md_dir_cache_s`（每 die 后端，CPU-only workspace）**

| 字段 | 大小 | 含义 |
|---|---:|---|
| `entries[2048]` | 14 KiB | Directory 本体：每个 region 一条 |
| `count` | 2 B | 有效 entry 数（固定层全填，通常 = 2048） |
| `ckpt.sequence` | 4 B | 当前目录检查点序号 |
| `ckpt.dirty` | 1 B | 有未写回目录检查点的变更 |
| `ckpt.dirty_gen` | 4 B | Directory 变更代数；每次 `md_entry_update` 自增 |
| `ckpt.covered_gen` | 4 B | 本次目录检查点写入所覆盖的 `dirty_gen` 快照（过期保护） |
| `l2p_live[4096]` | 8 KiB | 每个 gblock 上还有多少 region 的**最新位置**；也是 live 日志块判据（防御分支 / probe） |
| `cur.block[PLANE_NUM]` | 2 B × plane | **每 plane 一个**当前日志块 gblock（主副本→plane0、备副本→plane1） |
| `cur.page[PLANE_NUM]` | 1 B × plane | 该 plane 当前日志块下一可用页 |
| `cur.valid[PLANE_NUM]` | 1 B × plane | 该 plane 游标是否已建立 |
| `reclaim.bitmap` / `reclaim.count` / `reclaim.scan` | ~516 B | 待回收位图 + 计数 + 轮转起点 |
| `handle` | ~2.2 KiB | 回收/压缩 handle（含 `cp_buf[2048]`） |
| `ckpt.write_idx` | 2 B | 目录检查点池写点槽位 |
| `ckpt.cursor_valid` | 1 B | 目录检查点游标是否已定位 |
| `topo` | 3 B | 元数据所在芯片 |
| `alloc` / `total_writes` | 2 指针 | allocator + total_writes 窄指针（init 绑定；无端口结构体） |

**`md_handle_s` 关键字段**

| 字段 | 含义 |
|---|---|
| `phase` | `md_handle_phase_e`（见 §3.6.8） |
| `waiting` | 有命令在飞；完成服务函数清 |
| `compact_wanted` | 日志区可用块 ≤ `L2P_LOG_FREE_WATERMARK` 时请求压缩 |
| `dir_ckpt` | `md_dir_ckpt_write_s`（与 Checkpoint job 共用）：池几何/基址/槽位/序号/页序/写结果/擦除判定/持有者 |
| `victim` / `region_id` / `cur_region` / `moved` | 压缩的 victim / 游标 / 当前 region / 已搬数 |
| `reclaim_gblock` | 在飞擦除的 gblock（待回收集合在 `dir->reclaim.bitmap` 里） |
| `submit_deadline` | 连续提交不出去（> `FTL_SUBMIT_TIMEOUT_MS` 中止） |
| `timed_out` / `timeout_phase` | 超时归因（status 上报） |
| `reclaimed_count` / `error` | 单调回收计数 / 最近一次中止归因 |
| `hb` | 心跳基准（`log_heartbeat_s`） |
| `cur_source` / `cur_fallback` | 压缩读的源副本 / 是否已降级读过另一副本 |
| `slot` | 压缩搬移已取到、待写的槽 |
| `cp_buf[L2P_REGION_SIZE]` | victim region 页搬运缓冲（必须常驻，异步读完成与写之间跨多轮） |

**不变量**

1. **`entries` 容量 = 每 die 后端 region 数**：每个 region 都必须能登记自己的位置；
 容量不足会让“满则丢弃”丢掉已落到日志块的 region，重启后回落到“未映射” = 更新永久丢失。
2. **`l2p_live[g]` = 最新位置在 g 上的 region 数**。归零才可擦；各 plane 的当前写块除外。
3. **`md_slot_pair_append` 只取槽、不登记**；`md_commit_region` 只登记。两者分离是崩溃安全前提。
4. **目录检查点先于 victim 擦除**：压缩的顺序是“搬移 → 登记 → 目录检查点落盘 → 擦 victim → 归还”。
5. **`entries` 存 PBA，不存 PAA**；读取一律经 `md_entry_find`，不现场手写位置公式。
6. **未映射没有物理位置**：`md_slot_pair_append` 分配失败时返回 `NAND_PBA_INVALID`；不存在可回退的固定块。

**关键参数**：目录检查点池 32 块（`DIR_CKPT_POOL_BLOCKS`），每页 256 条、每次 16 页（主 8 + 备 8）、每块 4 条 record；L2P 日志区理想 64 块、每 plane 48 块、起始块 46（`L2P_LOG_IDEAL_BLOCKS` / `L2P_LOG_BLOCKS_PER_PLANE` / `L2P_LOG_BLOCK0`）；压缩触发活日志块 >64（`L2P_LOG_COMPACT_TRIGGER`）；Directory 2048 条（`METADATA_DIR_ENTRIES`），条目 7 B，目录检查点页 2048 B；元数据区结束 `FTL_METADATA_AREA_END`。

#### 3.6.5 地址模型：ring / locate / prepare

**ring 地址计算**

```text
records_per_block = PAGES_PER_BLOCK / pages_per_record
block = ring->first_block + record_idx / records_per_block
page = (record_idx % records_per_block) * pages_per_record + page_in_record
plane = ring->plane
return pba_make(topo->ch, topo->ce, topo->lun, block, plane, page, 0)
```

三个原语的分工：

| 原语 | 输入 | 输出 | 是否碰介质 |
|---|---|---|---|
| ring 地址计算 | 槽位 | 芯片地址 | 否 |
| `md_ring_locate` | 池几何 + 探针 | 最新有效槽 + sequence + 下一写槽 | **只读** |
| `md_ring_prepare_addr` | 写点槽 | 地址 + 是否需要先擦块 | 否 |
| `md_ring_prepare_write` | 写点槽 | 地址（需要时**同步擦**） | 是 |

`locate` 的快路径（利用“record 块内页对齐 + 池内顺序写”两个不变量，只读 O(块数) 页）：

```text
① 逐块读该块“末条 record”的廉价探针（只读第 0 页取 sequence）
② 第一个末条无效的块 = 游标块；所有块末条都有效（写满一圈）⇒ 游标块 = (最大 sequence 块 + 1) % N
③ 游标块内降序找最后一条有效 record
④ 写点 = 该 record 的下一槽；块内无有效 record ⇒ 块槽 0
⑤ 候选 = {全池最大 sequence 的末条, 游标块末条}，按 sequence 降序做整条校验
⑥ 快路径全失败 ⇒ 慢路径全池扫描（只在损坏时付全池代价）
```

**L2P 日志块的地址**不是 ring record：一页一个 region 副本。每次 flush 从**两个
plane 各取一页**（主副本 → plane0 的当前块，备副本 → plane1 的当前块），每 plane
的追加游标是 `(cur.block[p], cur.page[p])`。这样单个 plane 的块被擦/写坏时，另一
plane 的副本仍完整（依赖 L2 双副本冗余）；每个 plane 的块写满 64 页才换块。
任一 plane 的块满/无游标时换**该 plane** 的块：

```text
md_slot_pair_append
 ├─ 两 plane 各剩余 ≥ 1 页 ⇒ 各返回一页 PBA，page[p] += 1
 ├─ 某 plane 剩余不足 1 页/无当前块
 │ ├─ 该 plane 当前块已满且 l2p_live==0 ⇒ 先摘掉当前身份并登记（否则永远换不了块）
 │ ├─ md_reclaim_mark_all：把 l2p_live==0 且非当前的 LOG 块**只登记**进
 │ │      reclaim.bitmap（待回收位图，不擦；擦除由后台 job 异步做）
 │ ├─ md_log_rotate(dir, alloc, plane) 换块（固定区优先，满时借 OP）
 │ ├─ 设置 `cur.block[plane]` / `cur.page[plane]=0` / `cur.valid[plane]=true`
 │ └─ 各 plane 的 cur.block/page/valid 独立维护
 └─ 分配失败或整理 job 在飞 ⇒ 返回 NAND_PBA_INVALID（上层 FTL_AGAIN，
  等后台 job 擦完待回收块后重试）
```

**plane 由写序轮转决定，与 region_id 无关**。region 落在哪个 plane 完全由 PBA 携带，
读回一律经 Directory 查 PBA，所以不存在“region 奇偶决定 plane”的第二套坐标。

#### 3.6.6 流程（读路径：lookup 与启动加载）

**运行期 lookup**：

```mermaid
flowchart LR
 A["l2p_read miss"] --> B["l2p_load_start"]
 B --> C["owner = owner 解析(global_region) → l2p_owner_s"]
 C --> D["local_region 为 global DIE_MAX"]
 D --> E["md_entry_find L2P_REGION, local_region"]
 E --> F{"pba 有效"}
 F -- "是" --> G["ftl_async_read_page pba"]
 G --> I["ftl_l2p_op_callback 填入 cache line：LOADING → CLEAN"]
 F -- "否" --> H["line 直接置 CLEAN（entries 全 INVALID，不读 NAND）"]
```

**读图要点**：读命中 CLEAN/DIRTY；LOADING 返回背压；加载失败按未映射降级。

`md_entry_find` 是 `entries[]` 线性扫描（2048 条）。**它不读 NAND**——Directory
是 SRAM 常驻的；读 NAND 的是随后加载 region 页的命令（未映射则根本不发命令）。
元数据块判据的 live 日志块判定改用 `l2p_live[g]`（O(1)，不再扫 entries）。

**启动加载**（`md_load`）：

```text
① md_fixed_fill：铺基础层（与 md_init 共用）
 对 r = 0..2047：entries[r] = {type=L2P_REGION, id=r, pba=NAND_PBA_INVALID}
 （= 未映射；没有物理页，也没有固定回退位置）
② md_ring_locate(目录检查点池) 找最新“整条校验通过”的 record
③ 读胜者各页，逐页校验 chunk_index / sequence / layout_version，装配覆盖对应区间
 - 镜像池：每页先读 P0 副本；不可信时回退 P1 副本（sequence 必须等于被选中的
  record sequence，绝不跨 record 拼页）
④ 由装配后的 entries 重建 l2p_live[]：每个合法 pba 的 region 计数一次。
 - 日志块现在在**固定预留区 46..93/plane**；身份仍按分区表判，**不要**写死
  "block >= 某常量"（布局随介质版本演进）
⑤ 日志游标置无效（`cur.valid[plane] = false`）——首次追加从**固定 L2P 日志区**取一个
 已擦净块（`md_log_alloc`），绝不复用可能已编程的旧页；**目录检查点游标反向
 恢复**：locate 已给出 `ckpt.write_idx` / `ckpt.sequence`，直接置
 `ckpt.cursor_valid=true`，避免首次 flush 再扫一遍池
```

无有效目录检查点 ⇒ 返回错误，调用者转 `md_init`（fresh）或格式化（版本判据）。

#### 3.6.7 流程（写路径：append → 写页 → commit）

```mermaid
sequenceDiagram
 participant C as L2P cache
    autonumber
 participant D as Directory
 participant N as NAND
 participant J as metadata job

 C->>D: md_slot_pair_append
 alt 当前块剩余 ≥ 2 页
  D->>D: 两 plane 各返回一页 PBA, page[p] 加一
 else 块满/无当前块
  D->>D: md_reclaim_mark_all 只登记零活 LOG 块（不擦）
  D->>D: md_log_rotate 换块（固定区优先，满时借 OP）
  D->>D: 更新 cur.block[p] / cur.page[p]
 end
 D-->>C: 两页 PBA（主/备），失败为 false
 C->>N: 写主副本页异步
 N-->>C: 完成
 C->>N: 写备副本页异步（主成功后串行）
 N-->>C: 完成
 alt 两份都成功
  C->>D: md_commit_region(MD_COMMIT_PAIR)
  D->>D: 更新 region 的主/备 pba
  D->>D: l2p_live 旧各减一、新各加一
  D->>D: dirty 为 1, 旧块归零则置 reclaim.bitmap 位
 else 写失败
  C->>C: 行回 DIRTY, Directory 不登记
 end
 J->>J: md_handle 消费 reclaim.bitmap / 压缩 compact_wanted
```

**读图要点**：写失败保持 DIRTY；旧块归零后登记回收。

**为什么必须“先写后登记”**：

- 写失败/掉电在写页之前：槽位作废，Directory 仍指旧位置；旧页是上一份完整快照 ⇒ 映射回退一版，
 但 Journal 里有这次更新（写确认路径先 `jrn_append`），回放可恢复。
- 写成功但掉电在 commit 之前：新页是“孤儿”，Directory 仍指旧位置；同样由 Journal 恢复。
- **绝不出现**“Directory 指向未写页”——这是掉电安全的关键。

**`md_entry_update` 的定位**：它是“直接覆盖 entry”的低层写入，供固定层铺设、
目录检查点装配、测试使用；运行期 L2P region 的更新走 `md_commit_region`，以维护 live 位图。
两者不要混用。

**掉电/失败点**

- `md_slot_pair_append` 之后、写页之前 → 该槽作废；Directory 指旧位置；Journal 回放恢复映射。
- 写页成功、`md_commit_region` 之前 → 新页成孤儿；Directory 指旧位置；Journal 回放恢复。
- `md_commit_region` 之后 → 目录检查点可能还是旧的 ⇒ boot 从旧检查点加载后靠 Journal 回放补齐。

#### 3.6.8 流程（回收与压缩）

**为什么需要 live 位图**：一个日志块装 64 页 = 64 个 region 的最新位置。只有当这 64 个
region 全部被改写、最新位置都迁到别处后，这个块才没有活引用，才能擦。`l2p_live[g]`
就是这个计数；它只在 `md_commit_region` 里增减，并在 `md_load` 里重建。

**回收**（`reclaim.bitmap`（待回收位图） + `MD_JOB_RECLAIM`）：块进入回收前必须满足五条：

1. `l2p_live[g] == 0` **且该块上没有在飞写回的槽位预留**（`md_slot_is_reserved`，见下）；
2. `g` 不是任一 plane 的 `cur.block[plane]`（已满且零活的当前块会先被摘掉当前身份）；
3. BST 状态为 `LOG`（确实是本池独占的日志块，而不是恰好计数为 0 的用户块）；
4. **`dir->dirty == false`**（on-media 目录检查点已覆盖当前 Directory；见下方 ③→④ 契约）。

⚠ **条件 1 的后半句不可省**：live 位图 只统计**已 commit** 的位置。写回从
`md_slot_pair_append` 取槽到 commit 之间，槽里的数据还在写命令上、Directory 尚未
登记 ⇒ 该块可能 `l2p_live == 0`，但其实马上就会有活 region 落回来。此时换块/擦除
会把在飞数据连同其落点一起丢掉，写完成后的 commit 再把 Directory 指向已擦页
（重启后 region 读失败、映射丢失）。所以在飞写回在 `slot_resv[]` 里占一个
表项，块的"可回收"判据同时看它；commit/失败后释放。

登记点：`md_commit_region` 旧位置归零、`md_slot_pair_append` 换走零活旧块、换块时的
回收位图标记 扫描、压缩/擦除失败重试。**登记只置位，不碰 NAND**；
`md_handle` 的 RECLAIM 阶段逐块异步擦除，成功才清位并归还**固定 L2P 日志区**，
失败保留位下轮重试。运行期没有任何同步 `tERASE`（3 ms 会击穿服务配额）。

⚠ **登记 ≠ 可擦**：普通 L2P flush 在 `md_commit_region` 里登记回收候选时，新位置还只在
RAM Directory 里，on-media 目录检查点仍指向旧块。因此 `MD_JOB_RECLAIM` 在擦除前要求
`dir->dirty == false`；脏则先走 `CP_DIR_CKPT_*` 写一条目录检查点（`dir_ckpt_for_reclaim`），
落盘成功后才回到 RECLAIM。压缩路径原本就是 `CP_DIR_CKPT → CP_RECLAIM`，现在两条路径
共用同一条 ③→④ 契约。`dirty_gen` / `ckpt.covered_gen` 保证写入期间有新 commit 时目录检查点
不会被误标为"已覆盖当前 Directory"；目录检查点成功且未过期后才调用
回收位图标记，保证新登记的候选都不在刚写下的目录检查点引用集合里。

**压缩**（抗碎片）：日志区固定 96 块（两份活数据 64 + 工作余量 32）；随机 flush 会让很多块只剩 1–2 个活 region，
live 位图 长期不归零。触发判据是**活日志块数 > `L2P_LOG_COMPACT_TRIGGER`（64）**，
不是用户 Free Pool 水位；压缩挑**活 region 最少**的 victim，把它（以及后续仍能装进
同一新生块的稀疏 victim）连续搬进当前块，落目录检查点后擦 victim。一次新生块可退多个块。


`md_handle_s` 状态机：

```mermaid
flowchart TD
 IDLE["IDLE"]
 RECLAIM["RECLAIM"]
 CP_READ["CP_READ"]
 CP_WRITE["CP_WRITE"]
 APREP["CP_DIR_CKPT_PREP"]
 AERASE["CP_DIR_CKPT_ERASE"]
 AWRITE["CP_DIR_CKPT_WRITE"]
 CPRECLAIM["CP_RECLAIM"]
 DONE["DONE"]
 IDLE -- "reclaim.bitmap 非空且 dirty" --> APREP
 IDLE -- "reclaim.bitmap 非空且目录检查点已同步" --> RECLAIM
 APREP -- "for_reclaim + 目录检查点已落盘" --> RECLAIM
 RECLAIM -- "异步擦完清位归还" --> IDLE
 IDLE -- "compact_wanted" --> CP_READ
 CP_READ -- "读到一条活 region" --> CP_WRITE
 CP_WRITE -- "写成功继续下一条" --> CP_READ
 CP_READ -- "victim 扫完换下一个稀疏 victim" --> CP_READ
 CP_READ -- "victim 扫完无可装下候选" --> APREP
 APREP -- "写点需换块" --> AERASE
 APREP -- "无需擦" --> AWRITE
 AERASE --> AWRITE
 AWRITE -- "所有分页写完" --> CPRECLAIM
 CPRECLAIM -- "victim 擦完归还" --> DONE
 DONE --> IDLE
```

**读图要点**：live=0 才回收；擦前先写目录检查点；压缩搬多个稀疏 victim。

**顺序契约（不可倒）**：

```text
① 搬移 victim 的活 region → ② commit 到新位置 → ③ 写目录检查点（Directory 落盘）
→ ④ 擦 victim → ⑤ 归还固定 L2P 日志区（置 NONE，不回 Free Pool）
```

③ 必须早于 ④：否则掉电后目录检查点仍指向已擦块，那些 region 的映射永久丢失。
**普通回收**（没有搬移，只有 ③→④）同样适用：`md_commit_region` 释放旧日志块时就会登记
回收候选，但此时新位置只在 RAM Directory 里；所以 RECLAIM 必须先让目录检查点追上
Directory（`dir_ckpt_for_reclaim`），否则就是同一个掉电丢映射。

`dirty_gen / ckpt.covered_gen` 是这条契约的并发保护：目录检查点分 16 页异步写，期间可能有新的
`md_commit_region`。目录检查点准备阶段记录当时的 `dirty_gen`；提交阶段只有
`ok && dirty_gen == ckpt.covered_gen` 才清 dirty；否则保留 dirty，写下一整条目录检查点。


**失败不回滚**：任一 phase 失败 ⇒ 中止。已登记的 region 指向新页，未搬的仍指向 victim
（victim 不擦）⇒ 两边都有效，下次换块时重来。这是“宁可多占一个块，不丢映射”的取舍。

**服务函数不推进状态机**：`ftl_metadata_op_callback` 只记结果、release、改 phase；推进留给下一轮
`md_handle`。原因是 `CP_DIR_CKPT_PREP` 在游标未建立时会**同步**扫池定位，
在完成派发里跑就是嵌套泵。

**掉电/失败点**

- 目录检查点已落盘、擦 victim 之前 → victim 未擦，映射完整；下次压缩重来。
- 擦 victim 中掉电 → `l2p_live == 0` 才擦，且目录检查点已先落盘 ⇒ 无映射指向 victim。
- 回收日志块时掉电 → 仅在 `l2p_live == 0`、目录检查点已覆盖当前 Directory（`!dirty`）时擦；满足后无映射引用它。

#### 3.6.9 流程（目录检查点）

| 项 | 值/行为 |
|---|---|
| 一条 record | `DIR_CKPT_PAGE_COUNT = 16` 页（8 主 + 8 备），覆盖全部 2048 条 entry |
| 每页 | 自包含：magic + sequence + chunk_index + chunk_count + entry_count + layout_version + dirty_gen + 256 条 entry |
| 池 | 32 块，每块 4 条 record（64 页 / 16 页），共 128 个槽位 |
| 写序 | 池内 ring 轮转；写满一块先擦池内下一块 |
| 读取 | 找“整条校验通过”中 sequence 最大者；不取半条 |
| 触发 | `dirty` 置位后由元数据 job 异步 flush（无变更阈值），**或** 普通回收在擦除前强制 flush（`dir_ckpt_for_reclaim`）；Checkpoint 前也要求 flush；不在 `md_entry_update` 里同步做 |
| CRC | 无本层 CRC；完整性由下层 FC 的 per-CW CRC + ECC 保证 |

三段式（所有落盘站点统一）：

```text
md_dir_ckpt_write_begin(dir, &w, owner) ← w = {ring, base, idx, seq, need_erase, owner}
 ├─ 定位游标 + 取槽 + 自增 sequence；判定是否需先擦块
 └─ 返回 READY / CLEAN（不脏，跳过）/ BUSY（另一 writer 在写）/ FAILED
[metadata_dir_ckpt_erase] ← 仅 w.need_erase
md_dir_ckpt_page_build(dir, w.seq, chunk, &page) × 16 ← 纯 RAM 组页（8 主 + 8 备）
写 16 页（异步镜像写）
md_dir_ckpt_commit(dir, &w)
 ├─ 无论成败推进游标（半编程槽不可复用），并清 w.owner（之后的 abort 为 no-op）
 └─ ok **且** dirty_gen == covered_gen 才清 dirty；失败/过期整条作废，保留 dirty
```

**撕裂写（torn write）**：单页损坏只让该页作废；一条 record 要求所有页 sequence 一致，
所以半条 record 不会被采用，旧 record 仍在池里可用。

**“过期”保护**：prepare 时记下 `ckpt.covered_gen = dirty_gen`；16 页异步写期间若有新的
`md_commit_region`，`dirty_gen` 会前进。commit 发现不相等时保留 dirty，下一次 job
在新槽重写整条；**不允许**把“旧快照 + 新变更”误标为已落盘（否则回收会擦掉
目录检查点仍引用的旧块）。

**掉电/失败点**

- 目录检查点写一半 → 整条 record 校验失败；旧 record 仍有效。
- 目录检查点写入期间有新 commit → `dirty_gen != ckpt.covered_gen` ⇒ commit 不清 dirty；job 在下一槽重写整条。
- 目录检查点池 / 日志块 NAND 读失败 → record/页作废；回退到上一个有效的目录检查点；最坏走 full metadata rebuild。
- 介质版本不符 → `pfr_media_format` 全片格式化（§2.5）。

⚠ **“没有本层 CRC”不是漏洞**：元数据页的 FC CRC 由 `FTL_PAGE_CFG_META` 统一开启；
CRC 覆盖 META+USER，且自身在 ECC 码字内，能消除“ECC 误纠后看似成功”的假阳性。

#### 3.6.10 职责（与 L2P cache / Checkpoint 的交界）

| 交界 | 行为 |
|---|---|
| `l2p_flush_kick` | `md_slot_pair_append` → 写 region 页 → `ftl_l2p_op_callback` 成功 → `md_commit_region` |
| `l2p_owner_bitmap_snapshot` | Checkpoint 起点取本 die 的局部脏位图；Directory 不参与 |
| `md_is_busy` | CP 的 `cp_regions_flush` 用它区分“压缩在推进”与“真卡死”，不误计 stall |
| CP 的目录检查点阶段 | `md_dir_ckpt_prepare` / `md_dir_ckpt_page_build` / `md_dir_ckpt_commit`，与压缩 job 共用同一套三段式 |
| L2P 缓存的归属 | 归属解析返回 `l2p_owner_s {die, metadata_dir, alloc, topo, journal, sched}`；不返回整个 `ftl_ctx_s` |

**元数据块判据的三条分支**（full metadata rebuild / 建池共用）：

1. **固定分区**：遍历运行期分区表按 `first_block/block_count` 判区间；
 固定块号各 die 相同，**与 plane 无关**。L2P 日志区（46..93）也在这张表里，
 正常路径由本分支命中。
2. **已登记日志块**（防御分支）：扫 `entries[]` 找 `type=L2P_REGION` 且 pba 落在
 **固定区之外**的块——正常介质不会出现，只用于**旧布局/损坏 Directory** 的
 兼容判定；必须带 plane 比较（同一块号在另一 plane 可能是用户数据）。
3. **当前游标块**（防御分支）：当前写块 `cur.block[plane]` 可能还没有任何 region 指向它；
 同样必须带 plane 比较。它也在固定区内，分支 1 已覆盖。

漏掉 2/3 的 plane 比较会把另一 plane 的同号块一起排除——它既进不了 Free Pool，
又被 full metadata rebuild 跳过，落在任何池之外（容量白丢）。

#### 3.6.11 失败语义与掉电点

失败/掉电分支已并入 §3.6.7~§3.6.9 的对应步骤；本节不再单列表格。

#### 3.6.12 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.6.13 设计取舍

选择：固定根 + 专用元数据池 + L2P 日志区 + Directory。主要替代：全部固定 region 或纯动态分配。
差异：日志区固定预留 96 块并扣容量；Directory 管「页在哪」，页内 META 管「CW 是否仍有效」。完整论证见架构文档 §9.4。

---



<a id="s3-7" name="s3-7"></a>

### 3.7 Journal

#### 3.7.1 背景与需求

L2P cache 是 write-back (写回)：主机写成功时只改了 RAM，映射还没有写回 NAND。若此时掉电，
数据在 NAND 上、映射却丢了——数据永久不可达。

Journal 是 **L2P 的增量写前日志**：每次映射变更先追加一条 `(lba, old, new)`，
再改 cache。掉电后从 Checkpoint 水位之后回放，恢复映射。

没有 Journal 的替代方案是“每次写都同步把 region 页写回 NAND”，代价是每个 512 B 写
都要写 2 KiB region 页，写放大 4×，且前台等 NAND。Journal 把“持久化”和“写回”解耦：
Journal 追加是小的、顺序的；region 写回可以攒批、后台做。

#### 3.7.2 职责与边界

- **做**：记录格式（两种页型：16 B 通用条目 / 4 B 顺序流条目）、RAM 页缓冲、异步刷页 job、
 环形块切换与擦除、回放（两遍扫描）、写指针恢复、截断（plan/commit）。
- **不做**：不决定 Checkpoint 时机（§3.8）；不管理 region 位置（§3.6）；
 不决定 L2P cache 替换（§3.5）。
- **调用者**：写完成路径 Journal 预留 + `jrn_append`（cache 顺序写走 `jrn_seq_is_ready` +
 `jrn_append_seq`）、GC/WL 的 `MIG_FLUSH_JRN` 屏障、boot 的 `scan/resume/replay`、
 CP 的 `truncate_plan/commit`。

#### 3.7.3 结构与不变量

**页格式**（恰好 2048 B，两种页型由 magic 区分）：

| 页型 | Header | Entries | N |
|---|---:|---|---:|
| `JRN_PAGE_LBA` · LBA 显式（通用：host 写 / GC / TRIM） | 16 B | N × 16 B：lba / old_pba / new_pba / sequence | 127 |
| `JRN_PAGE_SEG` · 顺序流映射页（顺序写确认专用） | 16 B | N × 4 B：new_pba（lba = base_lba + 下标） | 508 |
| Padding | — | 余量 0xFF | — |

页头统一 16 B：magic 4 + page_seq 4 + entry_count 2 + block_seq 2 + base_lba 4；
`base_lba` 只对 `JRN_PAGE_SEG` 有效（`JRN_PAGE_LBA` 恒 0）。

`JRN_ENTRIES_PER_PAGE = (2048 - 16) / 16 = 127`；
`JRN_SEG_ENTRIES_PER_PAGE = (2048 - 16) / 4 = 508`（都必须推导；写死 128 会写穿 `page_buf`）。

`JRN_PAGE_SEG` 页的条目坐标全部隐式：`lba = base_lba + k`、`sequence = page_seq + k`。
`base_lba` **由首条 append 落定**（不在序列 START 时定）：顺序确认按提交序到达，上一段
的尾页可能在新 START 之后才确认，按首条确认的 LBA 定基准才能与确认序一致。
两种页型**不混装**：普通条目遇到顺序页会先把它刷出（空页也刷）。

**跨 host 命令续用**：Journal 序列开始在"顺序页已有条目 + 剩余空间 ≥ need +
`lba == base_lba + 条目数`"时**不刷页**，同一张页继续填到 504 条（63 pair ≈252 KiB）才
在写路径主动 END。`jrn_seq_room` 是写路径窗口收缩与页满断点的唯一判据；
`jrn_page_writes` 是页写次数观测口（`info` 的 `jf=`）。依据与端到端取舍见 §3.16.5。

**`l2p_jrn_s` / `jrn_handle_s`**：

| 对象 | 字段 | 含义 |
|---|---|---|
| `l2p_jrn_s` | `topo` | 目标芯片 |
| | `alloc` | 坏块查询/标坏走坏块查询 / 标坏（无端口结构体） |
| | `handle` | `jrn_handle_s`（本模块全部执行状态，见下） |
| `jrn_handle_s` | `phase` / `need_erase` / `target_*` / `from_*` / `waddr` | 异步刷页 job（IDLE/WRITE/ERASE） |
| | `current_block` / `current_page` / `current_entry` | RAM 写游标（`current_entry` 为 WORD：顺序页可到 508） |
| | `page_kind` / `page_base` | 当前页缓冲的页型 / 顺序页基准 LBA（首条 append 落定） |
| | `sequence_counter` | 全局单调序号 |
| | `merge_floor` | CP 水位；`sequence < merge_floor` 的条目不得原地合并 |
| | `pre_erased_block` | 已被 CP 预擦、回切时跳过擦除的块 |
| | `page_buf[2048]` | 当前页缓冲 |
| | `checkpoint_needed` / `emergency` | 85% / 95% 水位标志 |
| | `bad_mask` / `erase_fail_count` / `erase_fail_block` / 环满标志 | 环形块坏块策略（见不变量 6） |
| | `write_fail_count` / `write_fail_seq` / `write_fail_pending` | 持久性失败观测（F10 屏障） |
| | `hb` | 心跳基准（`log_heartbeat_s`） |

**不变量**：

1. **页是回放单位**：判据是 `page_seq + entry_count > cp_sequence`，不是只看页首页序号。
 只比页首会把跨水位那一页整页跳过，丢掉它的新条目。
2. **同 LBA 合并受 `merge_floor` 约束**：CP 后的覆盖写不能复用 CP 前的 sequence，
 否则块元数据增量回放按 sequence 过滤时漏记。
3. **同一块每圈只擦一次**：CP 预擦的块记 `pre_erased_block`，`jrn_handle` 换块擦除
 回切时跳过擦除。
4. **单飞行**：`job.phase != IDLE` 时不再起新页写；两条写会争同一页地址。
5. **回放不信任页内容**：Journal 模块整体不转断言——页头可能因掉电撕裂而非法，
 属预期情形，返回错误/跳过。
6. **环形块持续擦除失败的处理**：同一块连续失败 `JRN_ERASE_FAIL_MAX`（3）次 ⇒
 置 `bad_mask` + 标坏（两个 plane），跳到下一个可用块；全部不可用 ⇒
 环满标志，停止写入并拒绝新条目（绝不写未擦块，也不再无限重试）。坏块在
 `jrn_ring_scan` 中被跳过，不会把回放误判为“不完整”。

**关键参数**：Journal 环形池 4 块（`JOURNAL_BLOCKS` = `CW_NUM`）；页 2048 B、页头 16 B；每页 127 条通用条目、508 条顺序流条目（`JRN_SEG_ENTRIES_PER_PAGE`）；水位 85%/95%（`JRN_FULL_THRESHOLD` / `JRN_CRITICAL`）；magic `0x524F554A` / `0x4745534A`，无块哨兵 `0xFF`。

#### 3.7.4 流程（写路径）

```mermaid
flowchart TD
 A["写完成 ftl_confirm_write"] --> B["jrn_append lba, old, new"]
 B --> C{"当前页已有同 LBA 且 sequence 不低于 merge_floor"}
 C -- "是" --> D["就地更新 new_pba 不新增条目不消耗 sequence"]
 C -- "否" --> E["写 entry, sequence 加一, entry_index 加一"]
 E --> F{"页满 127 条"}
 F -- "否" --> G["返回"]
 F -- "是" --> H["jrn_handle 起异步页写"]
 H --> I{"页写完成"}
 I --> J{"需要换块"}
 J -- "否" --> K["推进写指针"]
 J -- "是" --> L["擦下一块跳过 pre_erased_block"]
 L --> K
```

**读图要点**：页满换块；先擦后写；失败保留待重试。

**host 写确认（capacity reserve）**：`ftl_confirm_write` 在追加前调用
Journal 预留预留本页 `n` 个槽位（按 mask 最坏情况，留 1 个空槽）。不足时
Journal 预留只调用 `jrn_freeze` 起**异步**页写并返回 `false`，confirm 直接返
`FTL_AGAIN` 待入账；**confirm 内不同步刷页、不调 `ftl_sync_submit_wait` / `ftl_op_drain`**。
预留成功后追加 `n` 条不会触发页满分支，Journal 页由 `jrn_handle` 在后续 service 轮
异步落盘。Journal 模块**不提供同步刷页出口**。

**屏障**：GC/WL 先在 `MIG_WRITE_SETTLE` 用 Journal 预留预留槽位（不足则挂起），
F10 屏障走 `MIG_FLUSH_JRN`：`jrn_handle` 冲刷半满页，等 job 空闲 **且
`write_fail_pending == 0`**。
页写失败时 pending 会阻止 victim 擦除，直到一次 Checkpoint Header 成功
（其 journal 水位 ≥ 失败点）把 L2P 落盘后才清除。

**失败/背压**

- 环形写满且 CP 未完成 → `emergency=1`，强制 CP；前台写入可能被背压。
- 页写失败 → 条目已随页缓冲丢弃；置 `write_fail_pending` + `checkpoint_needed/emergency`；迁移侧中止且不擦 victim；CP 把当前 L2P 落盘后清 pending。
- 顺序页确认坐标断裂 → `jrn_seq_is_ready` 刷页并返 false ⇒ 确认待入账重试（落新页）。

#### 3.7.5 流程（回放与恢复）

```text
jrn_replay(journal, cache, cp_sequence, &entries, block_ctx)
 第一遍：扫 4 × 64 = 256 页，收集 page_seq+entry_count > cp_sequence 的页
   → replay_pages[256]（栈上 2 KiB；下标必须 uint16_t）
 第二遍：按 (page_seq, entry_idx) 递增排序，逐页读、逐条应用
   - l2p_write_sync(lba, new_pba)（开机无人 drain CQ，用同步逃生口）
   - 写成功后检查 l2p_is_region_degraded(region)：若该行是“加载失败降级”
   的空基线，说明旧映射不可信 ⇒ block_ctx->ok = 0（回退 full metadata
   rebuild，不能报 restored；）
   - block_ctx 有效时同步维护 valid_count：new +1 / old -1
   （TRIM 只减 old；old == new 跳过）
   - 回放 materialize 回调（`pfr_materialize_pba`）失败/越界/下溢 ⇒ ok=0，调用者回退 full metadata rebuild
 Journal 续跑(latest, floor=cp_sequence)：写指针落到最新页之后，序号不回退
```

**为什么必须恢复写指针**：`jrn_init` 把游标复位到 `(block0, page0)`、序号复位到 1，
但 NAND 上的环形块**没有被擦**。不接回去会有两个后果：序号从 1 重来 ⇒ 新页排到旧页之后，
下次开机回放过滤把它们整页丢弃；写指针回到已编程页 ⇒ 二次编程（AND 损坏）。

**失败/背压**

- 回放某页读失败 → 跳过该页；该页条目丢失，映射回退一版。
- 回放基线 region 降级 → 降级 region 判据命中 ⇒ `block_ctx->ok=0`；旧映射不可信：回退 full metadata rebuild，不报 restored。
- 序号不连续 → 在该处截断；之后的页不应用。

#### 3.7.6 流程（自身掉电保护）

| 掉电点 | 现象 | 保护 |
|---|---|---|
| A：RAM 缓冲未落盘 | 丢当前页 ≤ 127 条 | 写确认路径已把映射更新交给 Journal；丢的是最近一页，属容忍窗口 |
| B：页编程中途 | 页（page）部分烧录 | FC per-CW CRC + ECC；坏页整页丢弃 |
| C：编程成功但返回途中掉电 | 不知是否成功 | magic + `entry_count` 精确定位；sequence 连续性检查 |

四层：FC 的 CRC/ECC（下层）、Header magic + entry_count、单调 sequence、
多块环形轮换（不是双写）。Journal 条目本身无独立 CRC——16 B 已被字段占满，
完整性靠整页 CRC/ECC + 页序判定。

**正常分支**

- 截断水位不覆盖全部已写条目 → `JRN_TRUNC_NO_TRUNCATE`，不截断；最旧块仍持有回放条目，安全。

#### 3.7.7 失败语义

失败分支已并入 §3.7.4~§3.7.6 的对应步骤；本节不再单列表格。

#### 3.7.8 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.7.9 设计取舍

选择：WAL + Checkpoint 截断。主要替代：无日志或只做全量快照。
差异：4 块环形、127/508 条页、85/95% 水位、同 LBA 合并。完整论证见架构文档 §9.6。

---


<a id="s3-8" name="s3-8"></a>

### 3.8 Checkpoint

#### 3.8.1 背景与需求

Journal 只增不减。如果永远不截断，环形块很快写满，启动回放也越来越长。
Checkpoint 的作用是：

1. 把当前 L2P cache 里的脏 region **全部写回 NAND L2P 表**；
2. 写一条 Header，记录“到此为止的 Journal 水位”；
3. 截断/预擦 Journal 的旧块；
4. 顺带把**块元数据**（每块状态/有效计数/池归属）做成快照，减少开机 full metadata rebuild。

没有 Checkpoint，Journal 会溢出，掉电恢复时间无界；没有块元数据快照，每次开机都要全盘扫描
（约 250~400 ms）。

#### 3.8.2 职责与边界

- **做**：触发判定（水位/写入量/定时/紧急）、CP job 状态机、region 脏位图快照、
 目录检查点协调、块元数据快照编码与落盘、Journal 截断协调。
- **不做**：不定义 Journal 记录格式（§3.7）；不定义目录检查点页格式（§3.6）；
 不决定 L2P 写回细节（§3.5）。
- **调用者**：后台 CP 触发 / 紧急 CP / CP 推进（`ftl_bg_job_e` 的
 `FTL_BG_JOB_CP_TRIGGER` / `FTL_BG_JOB_CP_EMERGENCY` / `FTL_BG_JOB_CP_ADVANCE`）；boot 的 `cp_pool_find_latest` /
 `cp_block_table_load`。

#### 3.8.3 结构与不变量

**`cp_header_s`（恰好 2048 B）**：

| 字段 | 大小 | 含义 |
|---|---:|---|
| `magic` | 4 B | `CP_MAGIC` |
| `sequence` | 4 B | 本池自己的单调序号 |
| `timestamp` | 4 B | 观测 |
| `region_count` | 4 B | 本 CP 覆盖的 region 数 |
| `region_bitmap[64]` | 256 B | 本 die 的局部 2048-bit 位图 |
| `journal_sequence` | 4 B | 截断/回放水位 |
| `barrier_wal` | 4 B | **全局 CP barrier**（同一 epoch 所有 die 相同） |
| `layout_version` | 4 B | 介质版本（v17 起含本字段） |
| `block_word_count` | 4 B | 块元数据 word 数（0 = 无快照） |
| `block_word_bytes` | 4 B | 每 word 字节数（2） |
| `block_page_count` | 4 B | 块元数据页数（4） |
| `block_crc32` | 4 B | 块元数据 words 的 CRC |
| `wear_entry_count` / `wear_entry_bytes` / `wear_page_count` | 4 + 4 + 4 B | 磨损快照几何（4096 / 8 / 16） |
| `wear_page_crc[16]` | 64 B | 每页磨损快照的 CRC |
| `record_pages` | 4 B | 1 + 4 + 16 |
| `lifetime` | 84 B | 终身计数块（自描述 magic/version/crc32） |
| `padding` | 1584 B | 补齐一页 |

**一条 record = 21 页**：块元数据快照 4 页（16-bit/块 × 4096 = 8 KiB）+ 磨损快照 16 页
（8 B/块 × 4096 = 32 KiB）+ Header 1 页。
**Header 是 commit 页**：块元数据页 + 磨损页必须先写，Header 最后写。

块元数据快照只存**块元数据**需要的量：`valid_count` / `state` / `temp` / 池归属；
磨损快照存 `erase_count` / `read_count` / `rr`（last_ecc / rising_count / health）。
`last_pe_ts` 不存（刻意 volatile，上电后从 0 开始）。

**块元数据 word 位域**（小端、显式移位）：

```text
valid_count(10) | state(3) | temp(1) | pool(2)
pool: 0=NONE / 1=OP / 2=SPARE
```

```mermaid
packet-beta
title CP 块元数据 word（16 bit；packet-beta bit0 在左）
0-9: "valid_count (10)"
10-12: "state (3)"
13: "temp (1)"
14-15: "pool (2)"
```

**读图要点**：valid 10 位、state 3 位、temp 1 位、pool 2 位；packet-beta bit0 在左。

**`cp_handle_s`**：

| 字段 | 含义 |
|---|---|
| `active` / `phase` / `waiting` | 单飞行 / 阶段 / 有命令在飞 |
| `failed` / `fail_phase` / `submit_deadline` / `timed_out` | 中止原因与提交 deadline |
| `region_bitmap[64]` | **job 起点**的本 die 局部脏位图快照 |
| `journal_seq` | job 起点取定的 Journal 水位 |
| `dir_ckpt_*` | 目录检查点池几何、基址、槽位、序号、页序、擦除判定 |
| `hdr_*` | Header 池几何、地址、槽位、序号、擦除判定 |
| `block_page` / `block_ok` / `block_words[4096]` | 块元数据快照进度与缓冲 |
| `wear_page` / `wear_page_crc[16]` / `wear_page_buf` | 磨损快照进度 / 每页 CRC / 组页缓冲 |
| `trunc.addr` / `trunc.next` | Journal 预擦块 |
| `cp_state` | `cp_state_s`：池 unique 序号 / 上次 CP 水位 / 写游标 / 游标有效位 / advance_next |
| `last_ms` | T3 定时基准（上次触发时刻） |
| `cache` / `journal` / `metadata_dir` / `alloc` / `topo` | 窄指针；total_writes 原端口字段无人读，已删 |

**不变量**：

1. **快照点在 job 起点**：脏位图与 `journal_sequence` 一起取定。异步 CP 跨多轮，
 若取“CP 末尾”的水位，CP 期间完成的 host 写会两边都不认（不 flush、不回放）⇒ 丢映射。
2. **顺序不可换**：flush regions → 目录检查点 → 块元数据快照 → 磨损快照 → Header → 截断 Journal。
 Header 一旦落盘，boot 就信 `region_bitmap` 里的 region 已在 NAND 上。
3. **flush 失败 ⇒ 中止**：不写 Header。否则 boot 会预载未落盘的 region。
4. **Header 写无论成败都推进池游标**：半编程槽不可复用。
5. **截断必须覆盖全部已写条目**：水位不足时拒绝截断，最旧块可能仍持有回放条目。
6. **完成服务函数不推进状态机**：`CP_DIR_CKPT_PREP` / `CP_HDR_PREP` 可能含同步定位，
 在完成泵里跑会嵌套泵；推进留给下一轮 `cp_handle`。

**关键参数**：CP 池 8 块（`CHECKPOINT_POOL_BLOCKS`）；一条 record 21 页（1 Header + 4 块元数据 + 16 磨损）；Header magic `0xCCCCCCCC`；触发间隔 1024 次写 / 10 s / Journal 增量 64（`CP_WRITE_INTERVAL` / `CP_TIME_INTERVAL_MS` / `CP_T3_MIN_JOURNAL_DELTA`）；CP epoch 超时 `CP_EPOCH_TIMEOUT_MS`。

#### 3.8.4 流程（触发条件）

| 触发 | 条件 | 行为 |
|---|---|---|
| **T1 水位** | Journal ≥ 85% | 设 `checkpoint_needed`，后台执行 |
| **T1 紧急** | Journal ≥ 95% | 设 `emergency`，任何负载档位都执行 |
| **T2 写入量** | 自上次 CP 起增量 ≥ 1024 | 后台执行 |
| **T3 定时** | 距上次 ≥ 10 s 且 Journal 增量 ≥ 64 | 后台执行（轻载不写空 CP） |

#### 3.8.5 流程（阶段与顺序）

```mermaid
stateDiagram-v2
    state "CP_IDLE" as IDLE
    state "CP_FLUSH_REGIONS" as FLUSH
    state "CP_DIR_CKPT_PREP" as APREP
    state "CP_DIR_CKPT_ERASE" as AERASE
    state "CP_DIR_CKPT_WRITE" as AWRITE
    state "CP_HDR_PREP" as HPREP
    state "CP_HDR_ERASE" as HERASE
    state "CP_BLOCK_WRITE" as BWRITE
    state "CP_WEAR_WRITE" as WWRITE
    state "CP_HDR_WRITE" as HWRITE
    state "CP_TRUNC_PREP" as TPREP
    state "CP_TRUNC_ERASE" as TERASE
    state "CP_DONE" as DONE
    [*] --> IDLE
    IDLE --> FLUSH: cp_job_begin
    FLUSH --> APREP: 所有脏 region 已持久
    APREP --> AERASE: 需换块
    APREP --> AWRITE: 无需擦
    AERASE --> AWRITE
    AWRITE --> HPREP: 16 页写完
    HPREP --> HERASE: 需换块
    HPREP --> BWRITE: 无需擦
    HERASE --> BWRITE
    BWRITE --> WWRITE: 4 页块元数据写完
    WWRITE --> HWRITE: 16 页磨损写完
    HWRITE --> TPREP: Header 落盘
    TPREP --> TERASE: 需预擦
    TPREP --> DONE: 无需
    TERASE --> DONE
```

**读图要点**：Header 是 commit；任一阶段失败都不写 Header。

| phase | 动作 | 失败 |
|---|---|---|
| `CP_FLUSH_REGIONS` | 按快照位图逐条调用 L2P flush，等 `inflight.flush` 归零 | 中止，不写 Header |
| `CP_DIR_CKPT_PREP` | 定位目录检查点游标 + 取槽 + 判定擦除 | 中止 |
| `CP_DIR_CKPT_ERASE` | 换块先擦 | 中止 |
| `CP_DIR_CKPT_WRITE` | 逐页写 16 页目录检查点 | 任一分页失败 ⇒ 整条作废，仍推进 |
| `CP_HDR_PREP` / `CP_HDR_ERASE` | 定位 Header 槽 / 换块擦 | 中止 |
| `CP_BLOCK_WRITE` | 逐页写 4 页块元数据快照 | 失败 ⇒ 中止，不写 Header |
| `CP_WEAR_WRITE` | 逐页写 16 页磨损快照（每页 CRC 存 Header） | 失败 ⇒ 中止，不写 Header |
| `CP_HDR_WRITE` | 写 1 页 Header（commit） | 无论成败推进游标；失败中止 |
| `CP_TRUNC_PREP` | 水位判定，算预擦块 | 水位不足 ⇒ 不截断 |
| `CP_TRUNC_ERASE` | 预擦 Journal 最旧块 | 失败仅 LOGW，仍记账（预擦只是磨损优化） |
| `CP_DONE` | 清 active，记日志 | — |

**失败/背压**

- 提交侧长期背压 → `submit_deadline` 超过 `FTL_SUBMIT_TIMEOUT_MS` 中止；下轮重试，不丢映射。

#### 3.8.6 流程（执行）

1. `cp_job_begin`：单飞行检查 → memset job → 快照局部脏位图 + `journal_seq` →
 `active=1; phase=CP_FLUSH_REGIONS` → `cp_job_step` 推进第一步即返回。
2. 每轮 `cp_handle` 续跑；有命令在飞时只打心跳。
3. 完成由 `ftl_checkpoint_op_callback` 按 phase 记结果、release、改 phase；**不**调用任务调用。
4. `CP_FLUSH_REGIONS` 用 `md_is_busy` 区分“压缩在推进”与“真卡死”，
 不把正常的长压缩计成 CP stall。

**失败/背压**

- L2P flush 失败 → 中止，不写 Header；boot 用上一个 CP + Journal 回放，一致。
- 目录检查点分页失败 → 整条目录检查点作废，保留 dirty；旧目录检查点仍有效。
- 块元数据快照失败 → 不写 Header；本次 CP 未提交，下次重来。
- 磨损快照失败 → 不写 Header；本次 CP 未提交；计数窗口延长，用户数据不受影响。
- Header 写失败 → 游标仍推进；中止；旧 Header 仍有效。
- Journal 截断失败 → 只记日志；预擦是磨损优化，不影响一致性。

#### 3.8.7 失败语义

失败分支已并入 §3.8.5 / §3.8.6 的对应步骤；本节不再单列表格。

#### 3.8.8 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.8.9 设计取舍

选择：全量快照 + 日志截断 + 崩溃安全提交顺序。主要替代：只回放或只快照。
差异：16-bit/块 + 8 B/块编码、21 页/record、T1/T2/T3 阈值。完整论证见架构文档 §9.7。

#### 3.8.10 全局检查点纪元（checkpoint epoch）（设备级两阶段）

单 die 的 Header 提交是本地动作；多 die 时若各 die 按各自最新 CP 恢复，掉电落在
epoch 中途会出现「部分 die 采纳新 barrier、部分回退旧 barrier」的全局不一致。
因此 CP 的提交与 journal 回收升为设备级两阶段：

1. **epoch 开启**：任一 die 的 `cp_job_begin` 在 `cp_epoch_active == false` 时开启
 epoch 并分配 `barrier_wal = ftl_cp_barrier_next`；其余 die 由 `ftl_cp_epoch_force`
 强制加入同一 epoch（`h->barrier_wal` 取 epoch 的 barrier）。
2. **commit 门**：各 die 推进到 `CP_HDR_WRITE` 时不再直接写 Header，而是等
 `cp_epoch_commit` 标志；`ftl_cp_device_step` 在所有 die 都到
 `CP_HDR_WRITE` 后置位 commit，各 die 才继续写 Header。
3. **truncate-all 门**：`CP_TRUNC_PREP` 等全部 die 的 Header durable
 （`cp_epoch_hdr_mask` 覆盖所有 die）；任一 die 失败（`cp_epoch_abort`）则本 epoch
 **全体跳过** journal 旧块回收，只复位水位标志——回滚到上一 barrier 时要靠本 epoch
 起点之后的条目重建 valid_count，缺任一条都会静默漏账。
4. **epoch 存活上界**：`CP_EPOCH_TIMEOUT_MS`（10 s）内未完成 commit 则中止本 epoch，
  abort 所有同 barrier 的 die，下一轮重新发起（避免单 die 卡死拖住全设备）。
5. **boot 共识**：开机时全部 die 先 `ftl_boot_prepare_scan`，再由
 `ftl_boot_barrier_consensus` 取「所有 die 都持有」的最新 barrier B（必要时经
 `cp_pool_find_barrier_le` 逐级下探），高于 B 的 die 回滚到 B 的 CP 记录并重判恢复
 计划；然后才 `ftl_boot_prepare_load`。某 die 无 CP（刚格式化）时只有 barrier 0 可
 对齐，与其它 die 的 CP 世代混合 ⇒ 拒绝启动，交由格式化流程处理。

`barrier_wal` 写在 CP Header 里，是 boot 共识与 WAL 回滚的唯一键；单 die 时共识退化
为自身最新记录（行为与旧版一致）。实现见 `checkpoint.c` 的
`ftl_cp_device_step` / `ftl_cp_epoch_force` 与 `power_failure_recovery.c` 的
`pfr_boot_barrier_consensus`。

---


<a id="s3-9" name="s3-9"></a>

### 3.9 分配器 / BST / Super Block

#### 3.9.1 背景与需求

NAND 的写必须落在**已擦除**的页上，而擦除以块为单位。FTL 因此需要一套块元数据：

- 哪些块是空闲且已擦除的（Free Pool）；
- 哪些块正在写（Open SB）、写满了（Closed SB）、是坏块、是元数据日志块、已退役；
- 每个块擦了多少次、读了多少次、还有多少有效 CW；
- 坏块替换的储备（Spare）与 GC 的性能缓冲（OP）。

没有统一账本，同一不变量会被多个模块各自手工维护，任一处漏掉就是**永久漏账**：
容量无声流失、GC 选错 victim、坏块被重新分配、`FREE` 字段说谎。

#### 3.9.2 职责与边界

- **做**：持有 BST（每块 20 B）与四个池（Free / OP / Spare / Closed 列表）；提供唯一的
 进出闸门；按 plane 选块、配对成 SB；维护 SB 写指针与关闭；提供磨损/有效性统计访问器。
- **不做**：不决定“什么时候 GC”（`gc.c` 的策略）；不执行搬移（`migrate.c`）；不定义坏块
 持久化格式（`bbt.c`）；不定义元数据布局（`metadata.h`）。
- **下游**：GC/WL/migrate、元数据目录、BBT、掉电恢复都读它。

#### 3.9.3 结构与不变量

`bst_block_s`（20 B × 4096 = 80 KiB，`_Static_assert` 钉住）：

| 字段 | 大小 | 含义 |
|---|---:|---|
| `erase_count` | 4 B | 擦除次数；动态 WL 选块、静态 WL 触发、GC 的 erase 项 |
| `last_pe_ts` | 4 B | 最近擦除时间戳；GC 的 age 项（刻意不持久化） |
| `read_count` | 2 B | read disturb 计数（自上次擦除）；预测搬移 |
| `valid_count` | 2 B | **CW 级**有效计数（0..512），GC/WL 的 valid 项 |
| `state` | 1 B | 互斥枚举：NONE/FREE/OPEN/CLOSED/LOG/RETIRED/BAD |
| `temp` | 1 B | HOT/COLD，正交于状态 |
| `sb_id` | 2 B | 反向索引到 SB；`UINT16_MAX` = 无 |
| `rr` | 3 B | `last_ecc` / `rising_count` / `health` |

五张表（每 die 后端；各自独立对象；落点由平台决定）：

| 数组 | 大小 | 作用 |
|---|---:|---|
| `blocks[FTL_BLOCK_TOTAL]` | 80 KiB | BST |
| `free_blocks[FTL_BLOCK_TOTAL]` | 8 KiB | Free Pool（全局块号） |
| `op_blocks[PLANE_NUM][204]` | 816 B | OP 池，每 plane 独立 |
| `spare_blocks[PLANE_NUM][50]` | 200 B | Spare 池，每 plane 独立 |
| `closed_sb_list[FTL_BLOCK_TOTAL]` | 32 KiB | Closed SB 列表（swap-remove） |

`super_block_s`（8 B）：`plane_blocks[PLANE_NUM]`（可为 `FTL_BLOCK_NO_PLANE` 哨兵）、
- `next_page`：当前写页；
- `temperature`：HOT / COLD；
- `is_open`：是否仍在写；
- `page0_programmed`：按 plane 的 page0 异步写屏障。

**池的分工**：

| 池 | 容量 | 用途 | 消费/补充 |
|---|---:|---|---|
| Free | 全部已擦除块 | 写分配、GC 归还 | 三级水位（下表） |
| OP | 204 块/plane | GC 性能缓冲，防止前台等 GC | 该 plane 的 Free 给出不块时补入 |
| Spare | 50 块/plane | 坏块替换，只出不进 | Spare 补池 |

| 水位 | 条件 | 动作 |
|---|---|---|
| ① 正常 | `free_count ≥ 32` | 不做后台 GC |
| ② 补池 | `8 < free_count < 32` **或任一 plane 的 free < 4** | 后台 GC（T1）；单 plane 饥饿也在其中（见 §3.12.4） |
| ③ 紧急 | `free_count ≤ 8` | 强制 GC（T4），写路径也兜底 |

**两个同值哨兵**（C11：同值 ≠ 同一坐标）：

- `FTL_BLOCK_NO_PLANE`（`UINT16_MAX`）：`plane_blocks[]` 里“该 plane 无块”的**存储态**，
 会写进 Closed 列表；
- `FTL_GBLOCK_INVALID`（`UINT16_MAX`）：选块失败的**瞬时返回值**，从不落盘。

**不变量**（文件头）：

1. **四类池各有唯一闸门**：Free 只走 `alc_free_push` / `alc_free_remove`；
- Free：只走 `alc_free_push` / `alc_free_remove`；
- OP：只走 `alc_op_push`（出池由 Free 补池内部完成）；
- Spare：只走 `alc_spare_push/pop`；
- Closed：只走 `alc_super_closed_add` / `alc_super_closed_remove`。
外部模块不裸写数组，读走访问器。
2. **`state == FREE` ⟺ 在 Free Pool 里**。入池置 FREE；出池只校验、不赋态，新态由转移
 归属者紧随其后赋值。**BAD 永不进池**（入池闸门 debug ASSERT + release 拒绝）。
3. **`closed_sb_list` 是 swap-remove 活列表**：借出的指针不跨调用有效；跨调用按值拷贝
 （migrate 的 victim 副本）。
4. **无归属的块是 NONE**：固定元数据区、OP 池、Spare 池不参与分配。
5. **选块以 Free Pool 数组为准**：选中即 `alc_free_remove` 必命中，避免“选中→移除失败→重选”死循环。

**关键参数**：Free Pool 目标水位 32、紧急水位 8（`FREE_POOL_TARGET` / `FREE_POOL_EMERGENCY`）；OP 10%（204 块/plane）；Spare 50 块/plane；Closed 列表上限 4096（`SUPER_BLOCK_LIST_MAX` = `FTL_BLOCK_TOTAL`）；BST 条目 20 B。

#### 3.9.4 流程（块状态机）

```mermaid
stateDiagram-v2
    state "START 开始" as START
    state "NONE 无归属" as NONE
    state "FREE 在 Free Pool" as FREE
    state "OPEN 正在写" as OPEN
    state "CLOSED 等待 GC" as CLOSED
    state "LOG L2P 日志块" as LOG
    state "RETIRED 退役" as RETIRED
    state "BAD 坏块" as BAD
    START --> NONE: 固定元数据 / OP / Spare
    START --> FREE: 建池擦除归还
    FREE --> OPEN: 成对分配
    OPEN --> CLOSED: 64 页写满
    CLOSED --> FREE: GC / 静态 WL 搬移擦除归还
    CLOSED --> RETIRED: 预测性退役（出池不标坏）
    FREE --> LOG: alc_op_alloc_log_block
    LOG --> FREE: l2p_live 归零擦除归还
    FREE --> BAD: 出厂扫描或探测判坏
    OPEN --> BAD: PROGRAM 失败
    CLOSED --> BAD: 运行时坏块或读不可恢复
```

**读图要点**：块状态互斥；BAD 是终态；退役块不入 Free Pool。

**失败/不变量**

- 入池块是 BAD → debug 停机；release 拒绝；防止把 BAD 覆盖成 FREE。
- 出池块不在池 → no-op（文档化契约）；幂等，不制造反向分叉。
- 退役块先入池 → 会被再次分配；违反不变量 2，必须出池后置 RETIRED。
- Closed 列表满 → 结构上不可能（容量 = 全部块）；真满即断言，不静默丢条目。

#### 3.9.5 流程（分配）

1. **分配一页**（成对分配）：
 - 取对应温度的 Open SB；写满 → `alc_super_close` → Closed 列表；
 - 从 Free Pool 逐 plane 独立选擦除次数最少的块（Policy B，不要求同号）；
 - 填 `out[plane]` 为当前页 PBA，`next_page++`；
 - Free Pool 空 → `FTL_AGAIN`（写路径触发紧急 GC 后重试）。
2. **关闭 SB**：`is_open=false` → 加入 Closed 列表；各 plane 块状态 CLOSED + `sb_id`。
3. **归还**：搬移擦除成功后 `alc_free_push` 入池并置 FREE；退役走
 `alc_free_remove` + RETIRED，**不得**先入池。
4. **日志块**：`md_log_alloc` 从**固定 L2P 日志区**（`[46,94)/plane`）取一块已擦净的
 空闲块（置 LOG）；擦除完成后 `md_log_release` 置 NONE，**不回 Free Pool**
 。

**失败/背压**

- Free Pool 空 → `FTL_AGAIN`；写路径起紧急 GC；持续为空则写失败。

#### 3.9.6 失败语义

失败/不变量分支已并入 §3.9.4 / §3.9.5 的对应步骤；本节不再单列表格。

#### 3.9.7 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.9.8 设计取舍

选择：每块 descriptor + Free/OP/Spare 池 + 跨 plane SB。主要替代：按需扫描或单池。
差异：有效计数为 CW 粒度，不维护逐页位图。完整论证见架构文档 §9.2。

---



<a id="s3-10" name="s3-10"></a>

### 3.10 坏块表

#### 3.10.1 背景与需求

NAND 的坏块有两类：

- **出厂坏块**：厂商在每块 page 0 的 spare 区写非 `0xFF` 标记；**擦除会永久毁掉标记**
 （Micron AN1819）。
- **运行时坏块**：PROGRAM/ERASE 失败、读恢复耗尽后判定。

没有 BBT：开机可能把坏块分给用户；坏块上的数据写到一半就丢；重启后不知道哪些块坏。
另一个更隐蔽的坑：**用过的芯片不能再做出厂扫描**——页编程 2112 B 会把 CW3 尾巴写进 spare，
spare[0] 变成 FTL 自己的数据；此时重扫会把所有写过的块（含目录检查点/Checkpoint）判成坏块。

#### 3.10.2 职责与边界

- **做**：坏块的持久化（`bbt_header_s.bad_map`）、出厂扫描（仅在空片）、运行时标记、
 Spare Pool 按 plane 补充。
- **不做**：不维护 RAM 块状态（BST 是唯一数据源）；不决定替换哪个块（调用方给 plane）；
 不做数据迁移（migrate）。
- **调用点**：`bbt_init`（boot）、写失败（`ftl.c`）、GC 擦除失败（`migrate.c`）、
 读恢复失败（`read_recovery.c`）、格式化（`pfr_media_format`）。

#### 3.10.3 结构与不变量

| 结构 | 字段 | 说明 |
|---|---|---|
| `bbt_header_s` | magic / sequence / total_blocks / bad_count / `bad_map[512]` | 540 B，一条 record = 1 页 |
| `bbt_state_s`（在 `alc_s`） | sequence / write_idx / cursor_valid / dirty / format_in_progress / rebuild_required / dirty_gen / flush_due / handle | 每 die 后端一份池游标 |
| `bbt_handle_s` | phase / waiting / dirty_gen / 心跳 | 异步持久化；状态查询直读 `bbt_state_s` 的 `format_in_progress` / `rebuild_required` / `dirty_gen` / `flush_due` |

不变量：

1. **出厂扫描只在空片执行**：介质已有 FTL 数据判据命中 ⇒ 拒绝扫描 + LOGE。
2. **先读后擦**：出厂标记必须在任何 PROGRAM/ERASE 之前读。
3. **标坏先出池、再置 BAD**：`alc_free_remove` 的断言要求块此刻仍是 FREE。
4. **RAM 只信 BST**：`bbt_is_bad` 只用于读持久化位图；运行时判定一律 `ftl_block_is_bad`。
5. **候选池**：BBT 名义块 + shared metadata spare（94..97）中、在 plane_mask 所有
 plane 上都非 BAD 的块组成候选表；自举期间直接扫描「名义块 + 全部 spare」，record 靠
 magic/sequence 校验，坏块/空块自然被忽略。候选表不落盘，每次开机重算。
6. **元数据 BAD 不走用户 Spare**：`block < FTL_METADATA_AREA_END` 或
 `l2p_live[g]` / 当前 plane 的 `cur.block[plane]` 指向该块（从 OP 借用的 L2P 日志块）⇒ 只置
 `alloc->pools->dirty`，由元数据 job 重算候选池；Journal / L2P 日志失块
 额外置 BBT header `reserved[1]` 的 **`BBT_FLAG_REBUILD_REQUIRED`**（本仓自拟），新 CP 落盘后清除。

**关键参数**：BBT 池 2 块；magic `0x424254AB`；坏块位图 512 B = 4096 bit（`BBT_BITMAP_SIZE` / `bad_map`）；出厂坏块标记列 2048（spare 首字节）；Spare 50 块/plane。

#### 3.10.4 流程（判定）

```mermaid
flowchart TD
 INIT["bbt_init"] --> LOAD{"bbt_load 池内有有效 record"}
 LOAD -- "是" --> REBUILD["bad_map 到 BST state 为 BAD"]
 LOAD -- "否" --> USED{"介质已有 FTL 数据"}
 USED -- "是" --> REJECT["拒绝出厂扫描 LOGE bad_count 为 0,运行时兜底"]
 USED -- "否" --> SCAN["逐块读 page0 列 2048 非 0xFF 则 BAD"]
 SCAN --> SAVE["bbt_store 写入池"]
 REBUILD --> RUN["运行时"]
 REJECT --> RUN
 SAVE --> RUN
 RUN --> MARK["PROGRAM ERASE 失败或 RR 耗尽"]
 MARK --> EXPEL["alc_free_remove"]
 EXPEL --> BAD["BST 置 BAD bbt-dirty 为 1"]
 BAD --> KICK["bbt_handle 异步写回"]
```

**读图要点**：出厂标记先读后擦；候选池跳过 BAD；sequence 最大者胜。

**失败/数据影响**

- 无有效 BBT 且介质已用过 → 拒绝扫描，坏块表从空开始；已知坏块靠运行时失败兜底，不会误标活块。
- 出厂扫描读列失败 → 保守判坏；可能多标，不会少标。

#### 3.10.5 流程（持久化）

1. **加载**：`bbt_load` 用 `md_ring_locate` 扫 2 块池，取 magic 正确且 sequence 最大者；
 恢复 `alloc->bbt` 游标与序号。
2. **出厂扫描**：逐块（含块 0）读 `OP_READ_COLUMN` 列 2048 的 spare 首字节；
 非 `0xFF` ⇒ 坏块。**只读不擦**。
3. **运行时标记**：标坏：出池 → 置 BAD → 清 valid → 置 dirty。
 ⚠ **清 valid 之后 L2P 仍可能指向该块**（预测性迁移读失败标坏、full metadata rebuild
 漏认）。因此覆盖写旧位置、TRIM、搬离源块的减计数必须走
 `ftl_block_sub_valid_if_live`（BAD 或 count==0 时跳过）；直接
 `ftl_block_sub_valid` 会在 debug 撞断言、release 把 uint16 回绕成 65535，
 虚高的 valid_count 会污染 GC/WL 的 victim 评分。悬垂映射现场由写确认路径的
 `[FTL] dangling` 日志留痕。
4. **持久化**：`bbt_handle` 装配 job；换块先异步擦，再写 1 页 record；完成由
 `ftl_bbt_op_callback` 推进游标。失败保留 dirty，下轮重试。
5. **补充**：Spare 补池从**坏块所属 plane** 的 Spare 池取一块，
 归还 Free Pool；池空则容量自然减少。

```mermaid
sequenceDiagram
    autonumber
    participant C as 调用方
    participant B as BBT job
    participant T as BST / allocator
    participant F as FC / NAND
    C->>B: 标坏 / dirty
    B->>T: 出池 + 置 BAD
    B->>B: 置 dirty
    loop service 任务调用
        B->>F: 若需换块先异步擦
        F-->>B: 擦完成
        B->>F: 写 1 页 BBT record
        F-->>B: 写完成
        alt 成功
            B->>B: 推进池游标 / 清 dirty
        else 失败
            B->>B: 保留 dirty，下轮重试
        end
    end
```

**读图要点**：标坏先出池再置 BAD；record 写失败保留 dirty；换块先擦后写。

**失败/背压**

- BBT 写失败 → dirty 保留，下轮重试；掉电后可能丢最后一次坏块更新。
- Spare 池耗尽 → 新坏块直接减少可用容量；用户容量下降，不丢已写数据。

#### 3.10.6 失败语义

失败分支已并入 §3.10.4 / §3.10.5 的对应步骤；本节不再单列表格。

#### 3.10.7 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.10.8 设计取舍

选择：BBT + Spare + 出厂扫描；不做 block remap 表。主要替代：两层映射表。
差异：固定元数据区按候选池 + shared spare，record 靠 sequence 扫描定位。完整论证见架构文档 §9.3。

---



<a id="s3-11" name="s3-11"></a>

### 3.11 磨损计数持久化与静态磨损均衡

#### 3.11.1 背景与需求

BST 里的 `erase_count` / `read_count` / `rr` 是**纯 RAM**，实例初始化的 memset 会清零。
如果不持久化，重启后：

- 动态 WL 不知道哪块擦得少，可能继续用已经磨损的块；
- 静态 WL 的 `max-min` 差值归零，永远不会触发；
- read disturb / 预测性退役的记录归零，劣化块被当成新块。

> **出处**：`docs/design/storage_controller_design.md` §5.5 —— "擦除计数必须
> 持久化，否则跨重启归零、WL 失效"；失效模式表：read disturb → "定期刷新、读计数、
> GC 搬移"。

静态 WL 的需求是另一个方向：GC 只回收"有效数据少"的块，冷数据所在的低擦除块
可能长期不被擦到；需要主动把冷数据搬走一次，让这些块进入磨损轮转。
方向与 UBI 一致：把**最冷的 used SB** 搬到**擦除次数最多**的空闲块上，低擦除块
空出来给热数据（动态 WL 优先选它）⇒ 擦除计数回升。

#### 3.11.2 职责与边界

- **checkpoint.c**：`cp_wear_page_build` 从 BST 组 16 页磨损快照；
 `cp_wear_table_load` 开机逐页校验并回填 BST。计数随 CP 记录**原子落盘**，
 没有独立 Wear 块。
- **wear_leveling.c**：静态 WL 的触发判定与 victim 选择；搬移交给 `migrate.c`。
- **不做**：不执行擦除/搬移；不决定 GC（`gc.c`）；不维护 BST（`allocator.h`）。
- **动态 WL** 不在本模块：它是 `alc_free_find_block` 的选块策略
 （选擦除最少者）。

#### 3.11.3 结构与不变量

| 结构 | 字段 | 说明 |
|---|---|---|
| `cp_wear_entry_s` | erase(4) / read(2) / last_ecc(1) / flags(1) | 8 B，按 **gblock 下标**存；定义在 `checkpoint.h` |
| CP Header 磨损字段 | `wear_entry_count` / `wear_entry_bytes` / `wear_page_count` / `wear_page_crc[16]` | 几何 + 每页 CRC |
| `wl_victim_s` | found / plane_blocks / valid_cw / read_count | WL 选块结果 |

不变量：

1. **绝对值 + CP 快照**：每次 CP 写整份磨损快照（不是增量），读回直接覆盖 BST。
2. **软状态**：两次 CP 之间掉电只丢一个 CP 窗口的计数，不丢用户数据；
 快照损坏只退化 WL/read-disturb 精度，**不得**触发格式化。
3. **WL 只选 Closed 块**：跳过 Open / 含坏 plane 的 SB；有效 CW ≥ **该条目自身容量**的 70%（`plane_count × FTL_CW_PER_BLOCK`，快照恢复出的单 plane 条目按单 plane 算）；
 按**平均擦除次数最少**（最冷）优先，同擦除次数下 valid_cw 多、read_count 高优先。
4. **目标方向固定**：静态 WL 的目的页对取 **Free Pool 中擦除次数最多**的块
 （成对分配），且不允许 OP 兜底；启动前沿
 `alc_super_prepare_wl_destination` 摘掉当前 cold SB，保证第一页新开 high-wear SB。
5. **WL 与 GC 共用一台迁移引擎与同一收尾（FREE）**：WL 只改 victim 来源；
 擦完归还 Free Pool，源块由动态 WL 优先选中写入，擦除计数回升。
 退役只属于预测性退役 / read recovery。

**关键参数**：磨损条目 8 B（`FTL_CHECKPOINT_WEAR_ENTRY_BYTES`），快照 16 页；ECC 趋势/健康掩码 `0x0F`/`0x03`（`CP_WEAR_RISING_MASK` / `CP_WEAR_HEALTH_MASK`）；静态 WL 门限 200（`WL_THRESHOLD`，UBI 判据缩放，本仓自拟）。

#### 3.11.4 流程（计算）

```mermaid
flowchart TD
 W1["timer: mig_wl_eval（每 5 s）"] --> W2["mig_wl_begin"]
 W2 --> W3{"间隔门 total_writes 不低于 1000"}
 W3 -- "否" --> W0["不触发"]
 W3 -- "是" --> W4{"max_free_ec 减 min_used_ec 不低于 WL_THRESHOLD"}
 W4 -- "否" --> W0
 W4 -- "是" --> W5["wl_select_victim 最冷 used SB valid 不低于 70 百分比"]
 W5 -- "无" --> W0
 W5 -- "有" --> W6["摘掉 cold SB 后启动迁移 job WL 目标取擦除最多的空闲块"]
 W6 --> W7["擦完归还 Free Pool"]
```

**读图要点**：UBI 差值触发；最冷 used SB 优先；目的块取高擦除空闲块。

**失败/数据影响**

- 磨损快照读失败 / CRC 错 → 计数从 0 开始；WL/read-disturb 精度下降，用户数据不丢。
- 磨损页写失败 → `block_ok=0`，整条 CP record 作废（不写 Header），游标推进一槽；下一 CP 重试。

#### 3.11.5 流程（触发/搬移）

1. **开机**：`cp_wear_table_load` 逐页读 16 页磨损快照（P0/P1 任一副本），
 每页用 Header 的 `wear_page_crc[p]` 校验，回填 BST 的 erase/read/rr 三组字段。
 无快照 / CRC 错 / 读失败 ⇒ 计数从 0 开始（软状态，非致命）。
2. **落盘**：CP job 在块元数据快照之后、Header 之前，逐页调用
 `cp_wear_page_build` 从 BST 组页并写入；每页 CRC 存进 Header 的
 `wear_page_crc[]`。Header 是 commit 页——它落盘才代表整条 record 有效。
 **持久化窗口 = CP 间隔**（水位/定时/强制触发）。
3. **静态 WL 触发**（UBI 模型）：判据只有 `max_free_ec − min_used_ec ≥ WL_THRESHOLD`，
 其中 `min_used_ec` = Closed 列表中**有效 CW ≥ 自身容量 70% 且无坏 plane** 的 SB 平均擦除
 次数最小值，`max_free_ec` = Free Pool 最大擦除次数。启动门
 `total_writes ≥ WL_MIN_WRITES`，求值节拍 `WL_EVAL_INTERVAL_MS = 5000`。
 搬移不改变擦除计数 ⇒ 差值不足时必须停止（否则是纯写放大）。
4. **选 victim**：与触发同门限，选平均擦除次数最小的 SB；平手看 valid_cw / read_count。
5. **搬移**：`mig_wl_begin` 先 `alc_super_prepare_wl_destination` 摘掉当前 cold SB，再起
 job；目标页对走成对分配（每 plane 取擦除最多的空闲块，无 OP
 兜底）。收尾 `MIG_POST_FREE`：擦完归还 Free Pool，源块由动态 WL 优先选中写入。

**失败/背压**

- WL 无 victim → 不触发，下轮再试；磨损继续累积。
- WL 搬移中分配不到目标页 → 中止且不擦 victim；数据无损，下轮重来。
- 擦除失败 → 标坏，不退役；数据由 GC/BBT 处理。

#### 3.11.6 失败语义

失败分支已并入 §3.11.4 / §3.11.5 的对应步骤；本节不再单列表格。

#### 3.11.7 设计取舍

选择：磨损快照随 Checkpoint 记录落盘 + 静态 WL（UBI 判据）。主要替代：独立 Wear 块或不持久化。
差异：8 B/块、16 页快照；`WL_THRESHOLD = 200` 为本仓自定（UBI 判据缩放），不冒充行业数值。
完整对照见架构文档 §4.7。

#### 3.11.8 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

<a id="s3-12" name="s3-12"></a>

### 3.12 GC 策略与迁移引擎

#### 3.12.1 背景与需求

异地更新会不断产生无效数据：一个 Closed SB 里可能只剩 10% 的有效 CW。空间要回收，
就必须把有效 CW 搬到新位置、更新 L2P，再擦掉旧块。没有 GC，Free Pool 只出不进，
写最终永久失败。

搬移本身很贵：最多 64 页 × 2 plane 的读 + 写 + 2 次擦，同步执行会阻塞完成泵数十毫秒。
而它有一个**在完成回调里**的入口（写路径分配不到页时的紧急 GC）。因此搬移必须是
**异步 job**：每轮只推进一条命令，host IO 与后台搬移在 superloop 上重叠。

#### 3.12.2 职责与边界

- **`gc.c`（策略）**：触发判定（空间压力 + 磨损）、victim 四维加权选择、共用读原语
 （`gc_read_page_with_lba` / `gc_decode_cw_lba`）。
- **`migrate.c`（引擎）**：`mig_handle_s` 状态机；GC / 静态 WL / 预测性退役共用一台。
- **不做**：不决定块元数据（allocator）；不决定坏块（BBT）；不做读恢复（RR）。
- **入口**：迁移引擎每轮推进在飞 job / 紧急 GC；周期评估由 timer 表三个独立任务驱动（GC 10 ms、WL 5 s、predict 1 s），同一轮按注册顺序仲裁单飞行；紧急请求只登记原因，完成服务
 `ftl_migrate_op_callback`（GC 与 WL 共用）。

#### 3.12.3 结构与不变量

`mig_handle_s`：

| 字段 | 含义 |
|---|---|
| `active` / `waiting` / `aborted` | 单飞行 / 有命令在飞 / 中止 |
| `phase` | `MIG_READ → READ_SETTLE → (WRITE → WRITE_SETTLE 或 WRITE_BATCH → WRITE_SETTLE_BATCH) → FLUSH_JRN → ERASE → DONE` |
| `kind` / `post` | GC/WL/PREDICT；GC+WL=FREE，PREDICT=RETIRE |
| `page` / `plane` | 当前页/plane |
| `victim` | **按值拷贝**的 SB（closed 列表 swap-remove，不能持指针） |
| `cw_bitmap[plane]` / `base` / `cw_lba` / `src` / `dst` | 本页逐 CW 有效位、页基址、META LBA、源/目标 PBA |
| `migrated` | 已搬有效 CW 数（>0 才需要 F10 屏障） |
| `page_buf[plane][2048]` | 页镜像（异步读落此、写从此取） |
| `alloc` / `journal` / `cache` / `total_writes` / `topo` | 窄指针（init 绑定；无端口结构体） |
| `submit_deadline` / `external_deadline` / `command_deadline` | 提交背压 / 等外部模块 / 等完成回调的 deadline |
| `timed_out` / `timeout_phase` | 超时归因（status 上报） |
| `fail_gblock[plane]` / `fail_count[plane]` | **每个 plane 源块**的连续读失败计数（跨 job 保留；整块迁移成功或标 BAD 才清） |
| `read_fail_streak` / `paused` | 系统性读失败熔断计数 / 已熔断标志（跨 job 保留；整块迁移成功才清零） |
| `inflight` | 已提交、未收到完成的命令数（batch 按条计，跨 job 保留）。>0 时三个 `*_begin` 拒绝启新 job：job 超时放弃后命令仍在 FC 侧，迟到完成会按新 job 的 phase 结算 |
| `state.timers_registered` | GC/WL/predict 三个 timer 任务是否已注册（求值节拍由 timer 表持有） |
| `state.counters.reclaimed` / `state.counters.novictim` | 单调进展计数（外部诊断直接读；纯标量，无封装价值） |
| `state.urgent_gc` | `mig_gc_request_urgent` 的登记位 |
| `state.error` | 最近一次中止归因 |

**不变量**：

1. **顺序**：先写新页 → 改 L2P + Journal → 等 Journal 落盘（F10）→ 擦旧块。**空 victim 也不跳过 F10**：上一个 job 提交的映射可能还在 Journal 页缓冲里，擦完掉电会让回放指向已擦块。
2. **分配不到目标页 ⇒ 中止且不擦 victim**。先擦后搬会丢掉尚未搬移的有效页。
3. **擦除失败不退役**：擦不掉的块归 BBT；同时标 RETIRED 自相矛盾。
4. **单飞行**：每 die 后端同时一个 migrate handle；GC/WL/predict 由调度器顺序与各自触发准入控制协调。
5. **有效性唯一真值是 META + L2P 反查**：没有常驻位图；`cw_bitmap` 是本次 job 的临时结果。
6. **源块 gblock 不缓存**：快路径（valid_total==0）不经过 READ（仍走 FLUSH_JRN → ERASE）；缓存字段会是 0。
 真值始终是 `victim.plane_blocks[plane]`。
7. **完成错误即中止**：READ / WRITE 完成带 `FC_CMD_STATUS_ERROR_MASK`（或数据拷出失败）
 ⇒ 中止 job，victim 不擦。只有**擦除页**（FC 的 desc 报 `FC_CW_STATUS_EMPTY`，即整条 CW 1 比特占比 ≥99%）才允许跳过；
 擦除页不是读错误——全 0xFF 的 CW 解码必然失败，FC 单独识别后按空页上报。
8. **提交时重查 L2P**：READ_SETTLE 到 WRITE_SETTLE 之间 host 写/TRIM 可能已改映射；
 只有 L2P 仍指向源 CW 才迁移，被抢先的 CW 跳过（不再引用 victim）。
9. **Journal 失败即中止**：`jrn_append` 返回 false、`l2p_write` 失败、
 或 Journal 页写失败 pending ⇒ 中止 job，victim 不擦；pending 直到 CP 确认 L2P 落盘。
10. **读失败按 plane 源块累计**：单页读成功**不**清零；同一源块累计
 `MIG_VICTIM_READ_FAIL_MAX`（3）次 ⇒ 标坏 + 摘除该 plane 的 Closed 条目，
 让 GC 换候选。否则坏页之前的页每轮先成功读一遍，
 阈值永远达不到 ⇒ 永久重选同一 victim、容量不再增长。两个 plane 块号不同，必须
 分开计数（交替失败不能互相清零）。
11. **只读已编程页**：搬移按 `victim.next_page` 截断扫描区间 `[0, next_page)`。
 半写块（提前关闭 / GC 目的块）的空洞页物理上是擦除态，既不该读、也不能因此判坏块
 。重建条目无法得知真实写指针时按满 64 处理，由 FC 的 `FC_CW_STATUS_EMPTY` 识别兜底。
12. **系统性读失败熔断**：连续 `MIG_SYSTEMIC_READ_FAIL_MAX`（8）个不同 victim 被标 BAD
 ⇒ `paused = true`，停止 GC/WL/predict 直到重启。计数与 `paused` **跨 job 保留**
 （启动迁移 job 的 memset 不得清掉），只在**整块迁移成功**时清零；逐 plane 擦除成功
 不算整块成功。
13. **空间 GC 必须有收益判据**：只按水位无脑搬 96–98% 有效的块会让
 满盘只读时 GC 可能空转（无有效 victim）；用 no-gain 退避与预擦除池避免持续空转。
 选块前逐候选过滤：
 - host **不在写**（`total_writes` 近 2 s 无变化）且 `free > 8`：`valid > 80%` 不搬；
 - `free ≤ 8`（紧急）：可回收 `< 1%` 不搬；
 - host **正在写**：不筛（`GC_BENEFIT_OFF`）。
 80% / 1% / 500 ms / 2 s 均为本仓自拟。过滤在 cost 评分**之前**做（否则可能因为
 「最差的块仍太有效」而漏掉更稀疏的候选）。
14. **无收益结论要退避，且能变成 NO_SPACE**：`GC_SELECT_NOT_WORTHWHILE` ⇒ 置
 `benefit.nogain` 并按 `GC_NOGAIN_BACKOFF_MS` 退避（有新建写 / 进入紧急水位 / 时钟缺失
 时立即重扫）；紧急水位下目的页也分配不到（`no free block`）同样置 no-gain。
 写路径在失速配额耗尽后据此报 `IO_ERROR`（不再无限 `FTL_AGAIN`）。

**关键参数**：victim 评分权重 500/200/200/100（valid/erase/temp/age）；GC 触发位 `0x01`/`0x08`；提交/等待超时 10/50 ms（`FTL_SUBMIT_TIMEOUT_MS` / `FTL_WAIT_TIMEOUT_MS`）；页镜像 2 × 2048 B。

#### 3.12.4 流程（触发与选块）

| 触发 | 条件 | 语义 |
|---|---|---|
| T1 水位 | `free_count < 32` **或任一 plane 的 free < `FREE_POOL_PLANE_LOW`(4)** | 主动补池 |
| T4 紧急 | `free_count ≤ 8` | 最后手段；写路径也兜底 |

> **单平面（plane）水位（本仓自拟）**：分配按 plane 成对取块，总水位不能代表成对
> 分配能力——`free=264` 但一侧为 0 时仍无法开新 SB。per-plane 计数由 allocator 的两个闸门
> （`alc_free_push` / `alc_free_remove`）维护，O(PLANE_NUM) 查询。

> 磨损均衡不在 GC 触发表中：由 `wear_leveling` 的 UBI 判据
> （`max_free_ec − min_used_ec ≥ WL_THRESHOLD`）在 host 空闲时独立启动。

**收益判据模式**（只对空间 GC）：

| 条件 | 模式 | 选块规则 |
|---|---|---|
| `free ≤ 8` | `GC_BENEFIT_EMERGENCY` | 可回收 ≥ 1% 才搬，否则记 `no-gain` |
| `free < 32` 且 host 正在写（2 s 窗口内 `total_writes` 有变化） | `GC_BENEFIT_OFF` | 不筛（满盘写必须靠搬移腾空间） |
| `free < 32` 且 host 不在写 | `GC_BENEFIT_IDLE` | `valid ≤ 80%` 才搬 |

`no-gain` 结论由 `mig_handle_s.benefit.nogain` 保存，退避 `GC_NOGAIN_BACKOFF_MS`（5000 ms）；
新建写、进入紧急水位、或时钟缺失（`now_ms == 0`）时立即重扫。紧急水位下若连目的页都分配
不到（迁移中止）同样记 `no-gain`——否则会陷入「选中 → 分配失败 →
abort」的循环。写路径的 `ftl_host_group_drain` 在连续无进展后把组判为 `IO_ERROR`，并打
`[FTL] no space: GC no-gain` 归因行。

victim 评分（cost 取小）：

```text
cost = 500·valid_ratio + 200·erase_ratio + 200·cold_penalty + 100·youth_penalty
```

- `valid_ratio`：有效 CW 占比（核心项）；
- `erase_ratio`：擦除次数 / 全表最大（避开临近寿命的块）；
- `cold_penalty`：HOT=0 / COLD=1000（HOT 数据自然失效快，优先回收）；
- `youth_penalty = 1000 - age_ratio`（越久没擦越优先，保证公平）。

平手取 `valid_count` 更小者；退化单 plane 条目跳过哨兵 plane。

**平面（plane）平衡偏好（本仓自拟）**：成对条目回收后两 plane 各 +1；单 plane 条目
只补一侧。当某 plane 的 free 低于 `FREE_POOL_PLANE_LOW` 且两 plane 不均衡时，victim 选择分成
两组——「成对条目 + 饥饿 plane 的单条目」优先，只有该组为空才退回「富 plane 的单条目」。
两 plane 都健康（`min ≥ 4` 或持平）时不引入偏好，保持原贪心。

> 单 plane 条目的来源是**恢复路径**（CP 快照 word 只有 16 bit，不含 `sb_id`，
> 见 `pfr_closed_sb_add`）。彻底消除需要持久化 block→SB 归属（`known_open_items.md`），
> 本轮用「水位 + 偏好」把不平衡限制在可恢复范围内。

#### 3.12.5 流程（搬移状态机）

```mermaid
stateDiagram-v2
    state "MIG_IDLE" as IDLE
    state "MIG_READ" as READ
    state "MIG_READ_SETTLE" as RS
    state "MIG_WRITE" as WRITE
    state "MIG_WRITE_SETTLE" as WS
    state "MIG_WRITE_BATCH" as WB
    state "MIG_WRITE_SETTLE_BATCH" as WSB
    state "MIG_FLUSH_JRN" as FLUSH
    state "MIG_ERASE" as ERASE
    state "MIG_DONE" as DONE
    [*] --> IDLE
    IDLE --> READ: mig_gc_begin / mig_wl_begin / mig_predict_begin
    READ --> RS: 读完当前页所有 plane
    RS --> WRITE: 反查 L2P 得 cw_bitmap
    RS --> WRITE: 本页全空洞
    WRITE --> WS: 写完当前页所有 plane
    WS --> READ: page 加一未到 64
    WS --> WB: 满足批处理条件
    WB --> WSB: 批次完成
    WSB --> READ: page 加一未到 64
    WS --> FLUSH: page 等于 64
    WSB --> FLUSH: page 等于 64
    FLUSH --> ERASE: journal job 空闲
    ERASE --> DONE: 两 plane 擦完
    DONE --> IDLE: 正常收尾 / 空块快路径
```

**读图要点**：READ→READ_SETTLE→WRITE→WRITE_SETTLE；batch 走 WRITE_BATCH/SETTLE；F10 后才擦。

#### 3.12.6 流程（搬移执行）

1. 触发求值在迁移引擎内部完成，GC 选块使用触发位掩码；启动入口只
 选 victim → 启动迁移 job（post 由 kind 决定）。
2. `MIG_READ`：逐页逐 plane 异步读 victim；完成时解 META 得 `cw_lba`，
 记 `rr_record_ecc` / `read_count`（预测性退役闭环）。**读错误 ⇒ 中止**（该 plane
 源块的 `fail_count++`；累计 3 次标 BAD + 摘除 Closed plane）；只有“无错误 +
 `FC_CW_STATUS_EMPTY`”的空页才跳过。
3. `MIG_READ_SETTLE`：**先 `l2p_is_ready` 前置**，全部就绪后才逐 CW 反查 L2P；
 仍指向本物理 CW 才置 `cw_bitmap`。半途而废会让 bitmap 一半有一半没有。
4. `MIG_WRITE`：本页有有效 CW ⇒ 成对分配 → 提交 CW 子集写。
 **写错误 ⇒ 中止**（victim 不擦）。
5. `MIG_WRITE_SETTLE`：先就绪前置；再逐 CW **重查 L2P**（host 写/TRIM 可能已抢先），
 仍指向源 CW 才追加 Journal → 写 L2P → 源块有效计数减一 / 新块
 `ftl_block_add_valid`。append/L2P 失败 ⇒ 中止。
 **cache program 批次**：读仍逐页走 READ/READ_SETTLE；当 cold SB 的 page0 已成功、
 余量 ≥4 页且非静态 WL high-wear 时，把最多 4 页攒进 `batch_buf`。满 4 页或到 victim
 末尾后进入 `MIG_WRITE_BATCH`：一次连续分配 N 个目的页对，提交 N 条 pair 命令
 （N≥2：首页只查 FAIL 的 15h、其余中间页查 FAILC 的 15h、末条 10h；N=1：普通
 op31），经批量提交一次
 全进 SQ。**中间页完成不记账**；全部成功后进入 `MIG_WRITE_SETTLE_BATCH`，先对 N 页
 做统一 L2P 就绪 + Journal 总容量预留，再逐页 `jrn_append → l2p_write → valid_count`。
 任一成员失败 ⇒ 关闭 cold SB、不擦 victim、不提交任何映射。
 **静态 WL 的 high-wear 目标选块**（每次强制新 SB、首块 page0）暂不批，走普通逐 plane 路径。
 **page0 补全**：wbuf 写 page0 时按 full pair 补零；GC 某 plane 的 page0 无数据时，
 在写该 plane 的 page>0 之前先写一页零。这样 page0 屏障可满足，full rebuild 的
 「page0 空白⇒整块空白」捷径始终成立。（**cache 写序列**例外地由有序管线自证：
 page0 失败会中止其后所有页，见 §3.16.5；独立程序者仍必须走这里的两道屏障。）
6. `MIG_FLUSH_JRN`：等 Journal job 空闲、`write_fail_pending == 0` **且页缓冲无待写条目**（F10）；空 victim 快路径也必须过这一关。
 `jrn_handle` 冲刷半满页；页写失败时 pending 会阻止擦除，直到 CP 把 L2P 落盘。
7. `MIG_ERASE`：逐 plane 擦；成功走 `alc_bst_note_erase`（erase_count / last_pe_ts /
 clear_valid）；`post==FREE` ⇒ 归还 Free Pool；`post==RETIRE` ⇒ 出池 + `rr_retire_block`；
 擦除失败且未 BAD ⇒ 标坏，置 `erase_failed`。
8. `MIG_DONE`：移除 Closed 条目；只有擦除成功且条目确实移除才
 内部 `state.counters.reclaimed++`（外部诊断直接读）/ 打 predict 日志；复位 job。

**失败/背压**

- 分配不到目标页 → 中止，不擦 victim；已搬移页指向新页，未搬移页仍指向 victim，下轮重来。
- NAND 读失败 → 中止，不擦 victim；该 plane 源块 `fail_count++`；空页（无错误 + `FC_CW_STATUS_EMPTY`）才跳过。
- NAND 写失败 → 中止，不擦 victim；该 plane 的 L2P 未动，源数据仍有效。
- Journal append 丢弃 / L2P 写失败 → 中止，不擦 victim；该 CW 的映射未持久化，前一 CW 的迁移保持有效。
- Journal 页写失败 → 置 `write_fail_pending`，中止 F10；pending 阻止一切 victim 擦除，直到 CP 确认 L2P 落盘。
- 提交侧超过 `FTL_SUBMIT_TIMEOUT_MS` 无进展 → 中止（`timed_out`）；数据无损，命令在飞由 NAND 超时保证完成。
- 擦除失败 → 未 BAD 则标坏一次；`erase_failed`；数据由 BBT/GC 处理，不计入 `reclaimed`。
- 同一 plane 源块读失败累计 3 次 → 标坏 + 摘除该 plane 的 Closed 条目；坏块被隔离，GC 换候选。
- 掉电 → 每 die 后端在飞迁移 job 最多一个孤悬 COLD SB；已入 Journal 的映射由回放恢复，未入账页成为垃圾；victim 未擦或已擦但 L2P/CP 已落盘。

#### 3.12.7 失败语义

失败分支已并入 §3.12.4~§3.12.6 的对应步骤；本节不再单列表格。

#### 3.12.8 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.12.9 设计取舍

选择：水位触发 + 有效性 victim + 后台异步 GC。主要替代：纯空闲 GC 或写路径同步 GC。
差异：磨损/温度/年龄附加评分；写路径分配不到页时可起紧急 GC。完整论证见架构文档 §9.12。

---



<a id="s3-13" name="s3-13"></a>

### 3.13 读恢复

#### 3.13.1 背景与需求

NAND 读会失败：保持性（retention）、读干扰（read disturb）、编程干扰（program disturb）都表现为 ECC 纠正位数上升，最终超过
纠错能力。直接向 host 返回 IO 错误太早——即使数据读不回来，也应该先搬走其余有效数据、
再退役这块，而不是让整块数据一起坏掉。同时用 ECC 趋势预测“还没坏但正在变坏”的块，
提前搬移。

主流企业级 SSD 的恢复管线是 read retry（切读电压/soft-decode）→ 邻居页辅助 →
异或（XOR）/RAID。**本仓器件/配置下前两级无效**：MT29F4G08 的 read-retry feature（0x89）
是保留地址、SLC 无 retry table、邻居页无法恢复目标页、RAID 关闭。因此本仓只保留：
**一次正常读 + 仅 `CRC_ERROR` 重读一次**；UNC / NAND_FAIL / TIMEOUT / FC_CMD_STATUS_META_ERROR
直接按失败结算并块退役。

#### 3.13.2 职责与边界

- **做**：读失败后的异步恢复状态机；per-block ECC 趋势（`rr` 在 BST）；预测巡检；
 退役（RETIRED）。
- **不做**：不做 XOR/RAID 恢复（未实现）；不执行搬移（调用 `mig_predict_begin`）；
 不决定坏块持久化（BBT）。
- **托管模型**：host 读失败时，把 pending 子操作托管给 RR job（保留 pending 项、
 不递减组在飞数）；job 一次只提交一条命令，完成由 `ftl_read_recovery_op_callback` 推进。

#### 3.13.3 结构与不变量

| 结构 | 字段 | 说明 |
|---|---|---|
| `rr_handle_s` | `stage` / `waiting` / `plane` / `attempt` / `pending_idx` / `page` / `recovered` / `all_ok` / `submit_deadline` | 单 job |
| | `owner` / `has_owner` / 窄上下文 | `rr_trigger` 登记的归属；cache/alloc/topo/page_scratch/pending 窄指针 |
| | `planes_recovered` / `planes_failed` / `error` | 观测计数与最近一次 abort 归因 |
| `rr_ecc_track_s`（BST） | `last_ecc` / `rising_count` / `health` | 每块 |
| `rr_block_health_e` | HEALTHY / WARNING / CRITICAL / DYING | 只升不降 |

**不变量**：

1. **`stage` 表示“当前该做/正在等的那一步”**；判“有无命令在飞”用 `waiting`，
 因为提交可能因背压失败（stage 不变但无命令）。
2. **一次只提交一条命令**；恢复不阻塞完成泵。
3. **托管项不递减组 outstanding**；恢复成功/失败由 job 统一结算。
4. **提交侧超过 `FTL_SUBMIT_TIMEOUT_MS` 无进展 ⇒ 按失败收尾**，不标坏块（避免把命令池泄漏当介质问题）。
5. **退役不是坏块**：RETIRED 仍可读、不再分配、不标坏；有效数据已搬走。

**关键参数**：ECC 上升阈值 4，高水位/上限 6/15（`RR_ECC_RISING_THRESHOLD` / `RR_ECC_HIGH_WATER` / `RR_ECC_MAX`）；read disturb 阈值 1000；提交超时 10 ms。

#### 3.13.4 流程（状态机）

```mermaid
stateDiagram-v2
    state "IDLE" as IDLE
    state "PLANE" as PLANE
    state "READ" as READ
    state "PLANE_END" as PLANEEND
    state "FINISH" as FINISH
    [*] --> IDLE
    IDLE --> PLANE: 领走托管的 pending 项
    PLANE --> READ: 找到本 plane 目标页
    PLANE --> PLANE: 本子操作不覆盖本 plane
    READ --> PLANEEND: 读成功
    READ --> READ: 仅 CRC_ERROR 且首次
    READ --> PLANEEND: UNC / NAND / META / 重试用尽
    PLANEEND --> PLANE: plane 加一
    PLANEEND --> FINISH: plane 等于 PLANE_NUM
    PLANE --> FINISH: 提交侧长期无进展
```

**读图要点**：托管项不递减 outstanding；CRC 只重读一次；失败标坏/迁移。

**正常分支**

- 首次读成功 → 拷回数据；ECC 趋势更新；host 读成功。
- CRC 重读成功 → 同上。

#### 3.13.5 流程（恢复执行）

1. host 读完成回调检测到**任一错误位**（`fc_cmd_status_has_error`：NAND_FAIL / FAIL_CACHE /
 TIMEOUT / FC_CMD_STATUS_DATA_ERROR / FC_CMD_STATUS_META_ERROR 全集——UNC/CRC/RAID 合并为 FC_CMD_STATUS_DATA_ERROR，META 单独；
 单看 NAND_FAIL 会把加扰页当成功交给 host）：pending 项 `op = READ_RECOVERY`、
 `command_id = NONE`，命令释放，`rr_handle`。
2. `rr_handle` 领走托管项，进入 `RR_STAGE_PLANE`；选本 plane 目标页（L2P region 加载中则原地等）。
3. `READ`：读目标页一次；**只有 `CRC_ERROR`** 允许再读一次（attempt=2）。
4. 其余错误（UNC / NAND_FAIL / TIMEOUT / FC_CMD_STATUS_META_ERROR），或 CRC 重读仍失败 ⇒ 直接 `RR_STAGE_PLANE_END`。
5. `RR_STAGE_PLANE_END`：成功则把 scratch 按 CW 偏移拷回 host buffer；失败则清零并按失败结算。
6. `RR_STAGE_FINISH`：释放 pending 槽 + 组聚合；失败且确认不可恢复 ⇒ 标坏 + 数据迁移。
7. **预测巡检**：`rr_predictive_scan` 找 health ≥ CRITICAL 的 Closed 块 →
 `mig_predict_begin`（搬空并退役）。

**失败/背压**

- 提交侧超过 `FTL_SUBMIT_TIMEOUT_MS` 无进展 → 按失败收尾，不标坏；避免误伤，由上层报 IO 错误。
- 预测搬移中分配不到页 → 中止，不擦 victim；数据无损，下轮重来。
- 全部失败 → 清零 + 标坏 + 迁移；该页数据不可恢复，其余有效数据被搬走。
- 退役块被再次分配 → 不变量违例；`MIG_POST_RETIRE` 必须先出池。

⚠ **器件约束**：`0x89` 在 MT29F4G08 是**保留地址**，SLC 也没有 read-retry table
（见 §6.2，用户明确不处理）。⇒ 多级读电压重试与邻居页辅助在本板上没有物理意义，
已移除；失败即块退役。

#### 3.13.6 失败语义

失败分支已并入 §3.13.4 / §3.13.5 的对应步骤；本节不再单列表格。

#### 3.13.7 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.13.8 设计取舍

选择：单次读 + CRC 重读 + 标坏/退役。主要替代：read retry / 邻居页 / RAID（本器件不可用）。
差异：4 级健康状态与 1000 次 read-disturb 阈值。完整论证见架构文档 §9.13。

---



<a id="s3-14" name="s3-14"></a>

### 3.14 引导与掉电恢复

#### 3.14.1 背景与需求

FTL 的运行时状态分两类：

| 状态 | 掉电后 |
|---|---|
| L2P cache（64 行）、块状态表（Block State Table, BST）、Free/OP/Spare 池、Closed 列表、各类写指针 | **全部丢失**（RAM） |
| 用户数据、页内 META、L2P region 页、目录检查点、Checkpoint、Journal、BBT、CP 磨损快照 | 留在 NAND |

没有恢复模块，开机后 L2P cache 是空的、Closed 列表是空的、Free Pool 可能把**写过的块**
当空白块分配——第一次写就会 AND 掉旧数据。恢复模块要回答三个问题：

1. 上一次是**干净关机**还是**异常掉电**？
2. L2P 映射从哪恢复到哪（Checkpoint 快照 + Journal 增量）？
3. 块元数据（状态/有效计数/池归属）从快照恢复，还是全盘扫描重建？

#### 3.14.2 职责与边界

- **做**：判定启动类型；编排“扫描 → 分类 → 恢复块元数据 / 回放 Journal / full metadata rebuild → 建池”的顺序；
 维护恢复结果与统计。
- **不做**：不定义 Journal/Checkpoint/目录检查点的记录格式（各模块自己拥有）；不做介质格式化
 （`pfr_media_format` 在版本判据命中时调用）；不处理 host IO。
- **上游**：`main.c` 的 `ssd_ftl_boot`；**下游**：Journal、Checkpoint、Metadata、Allocator、L2P cache。

#### 3.14.3 结构与不变量

| 结构 | 关键字段 | 说明 |
|---|---|---|
| `pfr_boot_type_e` | `FRESH / CLEAN / POWER_FAILURE` | 启动分类 |
| `pfr_boot_result_s` | `boot_type`、`cp_sequence`、`journal_entries`、`blocks_restored`、`scoped` | 观测/日志；由执行层最后一次性填满 |
| `pfr_plan_e`（内部） | `FRESH / SNAPSHOT / REPLAY / FORCE_REBUILD` | `pfr_boot_plan` 产出的唯一决策点 |
| `pfr_stats_s`（内部） | `closed`、`partial`、读错误计数、`l2p_degraded_cw`、`valid_cw`、`sub_zero` | 本次启动唯一统计；计数一律 `DWORD` |
| `pfr_block_table_s`（内部） | `word`、`loaded`、`restored`、`probed` | 块快照的显式对账进度；`pfr_boot_carve_pools` 断言 `probed` |
| `cp_handle_s.block_words` | 16-bit/块 × 4096 | Checkpoint 的块元数据快照，boot 时复用为加载缓冲 |
| `cp_handle_s.wear_page` / `wear_page_crc[16]` / `wear_page_buf` | 8 B/块 × 4096 → 16 页 | 磨损快照写进度 / 每页 CRC / 组页缓冲 |

不变量：

1. **块元数据快照先于 Journal 回放恢复**：回放要同步维护 `valid_count`，没有块元数据就没有记账对象。
2. **判型用整页**：`page_seq + entry_count <= cp.journal_sequence` 才是干净关机；
 只比页首页序号会漏掉跨水位那一页的新条目。
3. **三条路径都要 Journal 续跑**：环形块没有被擦，写指针/序号必须接回；
 否则二次编程或序号回退。
4. **Open SB 不续写**：快照/full metadata rebuild 都把 OPEN 降级为 CLOSED，整块交 GC。掉电可能留下半编程页，
 续写会二次编程；Policy B 下两 plane 的配对也无法可靠恢复。
5. **快照失败只回退 full metadata rebuild，不格式化**：格式化只由介质版本判据触发。

**关键参数**：启动恢复用 `page_seq + entry_count` 校验页序列；`replay_pages[256]` 记录回放页；恢复路径可用同步逃生口。

#### 3.14.4 流程（启动判定）

```mermaid
flowchart TD
 BOOT["pfr_boot_recovery"] --> LATEST["jrn_page_scan_latest 只读,不改状态"]
 LATEST --> FIND{"cp_pool_find_latest 有当前版本有效 Header"}
 FIND -- "否" --> FRESH["fresh full metadata rebuild 全扫 → carve"]
 FIND -- "是" --> LOAD{"cp_block_table_load"}
 LOAD -- "否" --> PFALL["块元数据走 full metadata rebuild 兜底"]
 LOAD -- "是" --> WEAR["cp_wear_table_load 软状态，失败只从 0 起算"]
 WEAR --> JUDGE{"page_seq entry_count 不高于 cp-journal_sequence"}
 JUDGE -- "是" --> CLEAN["clean restore probe pfr_boot_carve_pools"]
 JUDGE -- "否" --> PF["PF restore journal replay F4 probe pfr_boot_carve_pools"]
 PFALL --> FULL_SCAN["reset → full metadata rebuild → carve"]
 PF --> PFOk{"块元数据恢复一致"}
 PFOk -- "否" --> FULL_SCAN
 PFOk -- "是" --> READY["Controller 到 Ready"]
 CLEAN --> READY
 FRESH --> READY
 FULL_SCAN --> READY
```

**读图要点**：格式化先于恢复；快照失败由 rebuild 兜底。

**设备级两阶段（多 die 共识）**：单 die 时上述流程等价于一次 `pfr_boot_recovery`。
多 die 由 `main.c` 编排成三阶段：

1. 全部 die `pfr_boot_prepare_scan`（只扫 CP / journal，不加载块表）；
2. `pfr_boot_barrier_consensus` 取「所有 die 都持有」的最新 `barrier_wal`
   （必要时经 `cp_pool_find_barrier_le` 逐级下探），把高于共识的 die 回滚到共识 CP
   记录并重判恢复计划；
3. 全部 die `pfr_boot_prepare_load`，再逐 die `pfr_boot_replay`。

这样块表加载前 barrier 已一致，避免各 die 按不同 epoch 各自恢复（详见 §3.8.10）。

**失败/恢复**

- 无有效 CP → fresh + full metadata rebuild；旧映射不可达（介质已被格式化/版本不符时这是预期）。

#### 3.14.5 流程（恢复）

1. **扫描**：`jrn_page_scan_latest` 只读环形池，取 `(block, page, page_seq, entry_count)`；
 `cp_pool_find_latest` 用 `md_ring_locate` 扫 Checkpoint 池，取最新有效 Header，
 同时恢复本实例的 CP 序号与写游标。
2. **分类**：`pfr_boot_plan` 是唯一决策点，产出 `pfr_plan_e`：
 - 无有效 CP → **FRESH**；
 - `BBT_FLAG_REBUILD_REQUIRED` → **FORCE_REBUILD**（不尝试快照）；
 - `page_seq + entry_count <= cp.journal_sequence` → **SNAPSHOT**（Journal 已全部落入 L2P）；
 - 否则 → **REPLAY**（有未回放的增量）。
3. **fresh**：失效本归属的 cache 行/脏位 → **full metadata rebuild（重建 Closed 列表）→ carve 池**
 （carve 只把 state==NONE 的块入池）→ Spare 补池 → Journal 续跑。
4. **clean**：块元数据快照有效时 `pfr_restore_blocks`（先全量校验再应用）→ 按 CP 位图
 **逐 region 预载**（F4，不按 INVALID 行的 region_id 反查）→ probe 池块 →
 `pfr_boot_carve_pools` → Spare 补池；任一步失败 → reset → full metadata rebuild → carve。
 最后 Journal 续跑。
 - **live L2P 日志块的自愈**：这类块归 `metadata_dir` 所有、
  不在 allocator 池里，合法 word 是 `NONE + no pool tag`。校验阶段对
  `live 计数查询(dir, g) > 0` 的块放行，第 3 遍按 Directory 修正为 `LOG`
  （Directory 是 live 日志块身份的唯一权威）。否则旧版 full rebuild 留下的
  NONE/no-pool 会让**整份**快照被拒绝，每次冷启动都全盘重建。
5. **PF**：先恢复块元数据 → Journal 回放（所有 `page_seq+entry_count > cp_seq` 的页，
 按 `(page_seq, entry_idx)` 递增，last-write-wins；同步维护 valid_count）→ F4 →
 probe + `pfr_boot_carve_pools` + Spare 补池；失败 → reset → full metadata rebuild → carve。
 ⚠ **降级检测与范围化恢复**：`l2p_read_sync` 返回 OK **不等于**
 读到合法映射——连续加载失败后行会降级为“全未映射”。处理分两层：
 - Journal 回放 在降级基线上成功写入条目时**不再**清 降级标志：降级只丢该
  region 未被 Journal 覆盖的旧映射，**不影响** valid_count 增量（old/new PBA 来自
  条目本身）⇒ 保留块元数据快照，启动结果标 `bit=scoped`；
 - PFR 块探测 把降级 CW 单独计入 `l2p_degraded_cw`，**不再**计入
  读错误计数；只有真正的读失败才回退 full metadata rebuild。
 - 丢失的映射由 host 读路径按 `IO_ERROR` 暴露（不零填）；降级 region 记入 cache 级
  `region_degraded_bitmap`，行被驱逐/重载后仍能识别。
 - 代价：该 region 的 pre-CP 旧映射不可恢复；相关块 `valid_count` 仍按快照计（偏高、
  由 GC 迁移时逐 CW 反查自愈），无静默数据损坏。
6. **full metadata rebuild**：逐 plane/块扫 page 0 判空、找写指针；坏块/固定元数据块跳过；
 **live L2P 日志块按 Directory 显式置 `LOG`**（不能留 NONE：`cp_block_snapshot`
 只按 BST+池编码，NONE/no-pool 会让下一次开机的快照校验整份失败——）；
 写过的块建退化单 plane 的 Closed 条目；逐页读 META + 反查 L2P 回填 `valid_count`。
 full metadata rebuild **先于 carve**：否则被 carve 放进 Spare/OP 的写过块会同时成为 Closed 条目。
 - **空闲块快速判空**：页判空（解码路径：ECC 是否成码字 + 整条 CW 的 1 比特占比）⇒ 直接返回 0，**不再扫 64 页**。
  这把空闲块从 64 次读降到 1 次（本板 3392 个空闲块约省 21.7 万次页读）。
 - **写过的块**：从 page 1 继续找第一个空白页，并检测 hole（空白页后又有写过页
  ⇒ 返回整块让调用者逐页反查）。
 - ⚠ 快速判空依赖“顺序追加 + page 0 失败即关闭 SB、不继续写后续页”；若将来开放
  Open SB 续写/失败后继续写，必须恢复全块扫描，或在 page 0 空白后补读 page 63。

<!-- doc-policy: allow verification -->
**启动时间量级**（观测值，不是编译期常量）：

| 路径 | 量级 | 说明 |
|---|---:|---|
| clean + 块元数据快照 | ~150 ms + L2P 日志区恢复 | 不跑 full metadata rebuild；probe 只读池块 page 0 |
| power failure | ~250 ms + L2P 日志区恢复 | 多 Journal 回放 |
| L2P 日志区恢复 | ~0 | 非活块一律置 LOG + 登记回收（**不读介质**）；擦除按 free 水位懒执行（`md_reclaim_is_eager`）|
| full metadata rebuild 兜底 | ~400~550 ms（**空片**） | 全盘扫描 + 逐页反查 |

⚠ 上表 rebuild 行是**空片**量级（page 0 快路径一跳到底）。**写过的介质**上每个写过的
页要读两遍（找写指针 + 计 valid），时间随写入量线性增长；这是 full rebuild 的兜底代价，具体耗时见验证文档
（约 2500 个块 × 64 页 × 2 次页读，单次约 0.4–0.6 ms）。因此启动路径应优先命中
快照/回放，rebuild 只作兜底。
<!-- /doc-policy -->

**失败/恢复**

- 块元数据快照 CRC 失败 → 该快照丢弃，走 full metadata rebuild；用户数据不丢，恢复时间变长。
- 快照 word 非法且**不是** live 日志块 → 该快照丢弃，走 full metadata rebuild；保守：块账本可能不可信。
- Journal 回放某页读失败 → 跳过该页，继续其余页；该页条目丢失，映射可能回退到上一版本。
- L2P region 加载降级（两份副本都读失败）→ 行 CLEAN + 全 INVALID + `degraded=1`，置 cache 级降级位图；保留快照走**范围化恢复**（`bit=scoped`）；该 region 未被 Journal 覆盖的旧映射丢失，host 读该范围返回 `IO_ERROR`；其余数据不受影响。
- 块元数据恢复与 probe 不一致 → reset → full metadata rebuild → carve；以介质为准，块元数据重新计算。
- full metadata rebuild 中某块读失败 → 跳过该块；该块数据不可恢复，后续由 GC 处理。

**正常自愈**

- 快照 word 为 `NONE/no-pool`（live L2P 日志块）→ **不丢弃**：Directory 是权威，第 3 遍修正为 LOG；自愈旧版 rebuild 留下的快照，避免每次冷启动全盘 rebuild。

⚠ **恢复路径不在完成派发里**：它在 superloop 之前运行，无人 drain CQ，所以允许使用
`*_sync` 逃生口（内部自旋泵）。服务函数禁止调用这些同步口（会嵌套泵）。

#### 3.14.6 失败语义

失败分支已并入 §3.14.4 / §3.14.5 的对应步骤；本节不再单列表格。

#### 3.14.7 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.14.8 设计取舍

选择：快照 + Journal 增量 + 全盘扫描兜底。主要替代：只扫描或只回放。
差异：块元数据快照按 16-bit/块编码，fresh / clean / PF 三分支判型。完整论证见架构文档 §9.1。

---



<a id="s3-15" name="s3-15"></a>

### 3.15 FTL↔FC 接口

#### 3.15.1 背景与需求

FTL 不能直接操作 NAND：NAND 命令有严格的时序、地址周期、ECC/CRC/加扰配置；
FTL 只应该表达“读写哪一页/哪些 CW、数据在哪”。FC 层负责：

- 把 FTL 的请求翻译成 ONFI 命令链（含 Multi-Plane、ISSUE/WAIT/FETCH）；
- 对数据做 CRC、BCH 码（BCH）ECC、随机加扰；
- 管理命令池/描述符池/缓冲池/SQ/CQ；
- 在完成时给出 per-CW 状态（成功/ECC 位数/NAND_FAIL）。

没有这层，FTL 会被 NAND 时序与数据保护细节淹没，且无法复用 FC 的多平面/流水线能力。

#### 3.15.2 职责与边界

- **做**：CW 子集的描述符链构造、数据拷贝、PBA→PAA 转换、同步/异步页原语、
 同步等待器。
- **不做**：不实现 NAND 引擎/时序；不决定 FTL 的映射与空间管理；不拥有完成派发
 （§3.2）。
- **调用者**：FTL 所有需要碰 NAND 的模块（L2P、Journal、CP、Metadata、GC/WL、RR、BBT、PFR）。

#### 3.15.3 结构与约束

| 配置 | 用户数据 | 元数据 |
|---|---|---|
| `operation` | normal/multi-plane program/read | 同左 |
| `crc` | ENABLE | ENABLE |
| `random` | ENABLE（加扰） | DISABLE |
| `ldpc` | BCH | BCH |
| `page_type` | LP（SLC） | LP |
| `meta` | 本命令的扇区 LBA | 不填/0 |

关键字段与易错点：

- **没有 `cmd->lba`**：LBA 走 `cmd->meta`；FC 侧按 `(meta & ~PLANE_CW_MASK) | (plane<<2) | cw`
 铸出逐 CW 的扇区 LBA。
- **按位图建链是两参**：位图由 FTL 的
 `ftl_cw_span_mask` / `fc_command_plane_span_cw_bitmap` 算出；`config.cw` 不参与建链。
- **`cmd->paa` 只能是 `pba_to_paa` 的结果**；FTL 业务层不手写 PAA 位运算。
- **`cmd->config.ch/ce/lun` 从 PBA 高位拆出**；多实例下命令必须回到正确芯片。

**关键参数**：FC 页配置 `FTL_PAGE_CFG_META` / `FTL_PAGE_CFG_DATA` / `FTL_PAGE_CFG_DATA_ANY` 决定 CRC/加扰/ECC 组合；命令池/描述符池/缓冲池 64/256/128×528 B；SQ/HSQ/CQ 64/16/64。

#### 3.15.4 流程（写序列）

```text
① 成对分配 → 各 plane 的新 PBA
② cmd->config.operation = (nplanes==2) ? MULTI_PLANE : NORMAL
 cmd->config.multi_plane = nplanes
 cmd->config.crc/random/ldpc/page_type 按上表
 cmd->meta = 窗口基址
③ ftl_cmd_build_ppa_pair_cw(cmd, new_pba, cw_bitmap) // desc 链
④ 按 CW 写数据(cmd, wbuf.data, cw_bitmap, true) // 按 plane-major 槽位散射取数
⑤ 提交命令(cmd, FTL_OP_HOST_IO, NULL)
⑥ 完成：检查 per-CW status/ECC；成功才走 confirm 路径
```

```mermaid
sequenceDiagram
    autonumber
    participant T as FTL
    participant C as FC 命令构造
    participant Q as FC 队列
    participant N as NAND
    T->>T: 成对分配 PBA
    T->>C: 配置 operation / meta
    T->>C: 按 CW 位图建描述符链
    T->>C: 按 plane-major 写数据
    T->>Q: 提交命令
    Q->>N: multi-plane program
    N-->>Q: 完成 + per-CW status
    Q-->>T: completion
```

**读图要点**：FTL 只表达页/CW 与数据；FC 负责命令链与数据保护；完成按 per-CW 状态确认。

#### 3.15.5 流程（读序列）

```text
① l2p_read 得到 PBA（或 wbuf 命中）
② 按 (plane, page) 分组；CW 子集由 LBA 在页内的位置决定
③ ftl_cmd_build_ppa_pair_cw / ftl_cmd_read_data
④ 提交命令(tag=HOST_IO 或 L2P，ctx=pending/line)
⑤ 完成：数据已拷进 buffer/line；状态检查
```

```mermaid
sequenceDiagram
    autonumber
    participant T as FTL
    participant L as L2P cache
    participant C as FC 命令构造
    participant N as NAND
    T->>L: 查 LBA → PBA
    L-->>T: PBA / 未映射
    T->>C: 按 plane/page 分组 + 位图建链
    T->>N: 提交读命令（经 FC 队列）
    N-->>T: 数据 + per-CW status
    T->>T: 拷回 buffer / 更新读计数
```

**读图要点**：读路径同样只经 FC；数据在命令完成时拷出；short chain / 错误位按失败处理。

**失败/背压（读写序列共用）**

- 命令池 / 描述符池 / 缓冲池满 → `FTL_AGAIN`；调用者保留状态，下轮重试。
- SQ / HSQ 满 → `FTL_AGAIN`。
- 命令超时 → `FC_CMD_STATUS_TIMEOUT`；job 的 stall 计数兜底。
- per-CW NAND_FAIL → 完成状态返回失败；写：关 SB + 标坏；读：进 RR。
- ECC 超限 → 完成状态返回 UNC；读：进 RR；写：视为失败。
- 建链 / 配置错误 → debug ASSERT；release 可能静默；这是 FC 层最贵的一类，必须用负例验证。

#### 3.15.6 结构（不变量与禁止项）

| 约束 | 原因 |
|---|---|
| 不直接调 NAND 页读 / 页编程底层入口 | 绕过 FC 的 CRC/ECC/加扰与队列 |
| 不直接操作 NAND 引擎状态机/寄存器 | 破坏 FC 的时序与多命令调度 |
| 不手动分配描述符 | 必须走按位图建链 |
| 不在 FTL 业务层手写 PAA/地址掩码 | PBA/PAA 位序不同，现场转换已多次算错 |
| 不把 `ASSERT` 当运行时错误处理 | FC 配置错误可能静默损坏介质；需要 release 拒绝 |

#### 3.15.7 失败语义

失败分支已并入 §3.15.4 / §3.15.5 的对应步骤；本节不再单列表格。

#### 3.15.8 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

#### 3.15.9 设计取舍

选择：FTL 只表达逻辑请求，FC 负责介质命令与数据保护。主要替代：FTL 直控 NAND。
差异：CW 子集位图建链、命令 meta 携带扇区 LBA、固定 FC 池深。完整论证见架构文档 §9.14。

---


<a id="s3-16" name="s3-16"></a>

### 3.16 cache 序列（cache read / cache program）

#### 3.16.1 背景与需求

主机通过 USB MSC 按 16 KiB 传输段交付数据，一段 = 32 LBA = 4 个 pair 页；Windows/Linux
的 USB 存储驱动还会把一次大 `WriteFile` 拆成 ~57 KiB 一条的 SCSI WRITE 命令
（板端实测 `wr chunk calls / 写序列 starts ≈ 3.58`）。若每个传输段 / 每条命令都重开
设备序列，NAND 的 cache program 管线不断被打断，命令开销（`80h-地址-数据-10h` 启动、
每页 `tPROG` 前的握手）无法与数据重叠。

本仓把"连续访问"做成**两层**，边界都由 FTL 自己判定：

| 层 | 延续判据 | 主动断点 |
|---|---|---|
| **设备 cache 序列**（START/SEQ/END） | `cache_stream.seq.next_lba == 下一段起始 LBA`——**跨 host 传输段、跨 host 命令、跨物理 block**延续 | Journal 顺序页写满（≈63 pair / 252 KiB）/ LBA 不连续 / 空闲 / flush / 收尾块时开不出新块 |
| **Journal 顺序页**（JSEG） | 同上（LBA 连续且页内有空间） | 页写满（504 条）/ LBA 不连续 / 空间不足一个窗口 |

为什么设备序列能跨 host 命令：控制器改成 **易失写缓存（volatile write cache）** 语义——**所有**写
段落（含一条命令的最后一段）在提交后立即回执，主机不必等最后一页的 `FAIL_CACHE` 就能
发下一条命令。写段的最终失败不再属于那一条已回执的命令，而是作为 **deferred error**
由**下一条能承载状态的命令**（READ / WRITE / SYNC CACHE）上报一次。这对应主流 SSD 的
"写缓存 + 延迟错误"模型（见 §3.16.9）。

与相邻模块的分工：

- **控制器**：槽管理、提交即回执（volatile write cache）、deferred error 转发、
 `cmd_remaining`（命令末尾事实）。
- **FTL**：顺序流检测、设备序列开关与延续、填充页（dummy page）有序收尾、Journal 顺序页配额、
 `FAIL_CACHE` 逐页确认。
- **FC**：只提供"链"把窗口命令原子、连续入队；start/middle/end 的语义在 FTL。

#### 3.16.2 职责与边界

- **做**：顺序流检测（`cache_stream.rd/wr`）、窗口收集/构建、序列状态机、准入控制旁路、
 `FAIL_CACHE` 逐页确认、**填充页（dummy page）有序收尾**、Journal 顺序页跨命令续用与页满断点、
 页数据异步拷贝流水（host/上游字节缓冲 → FC 页缓冲）、
 `info` 的 `cr=` / `cw=` / `sw=` / `pc=` / `jf=` / `d4=` 计数。
- **不做**：FC 序列句柄 / tag；IRQ 驱动；多 LUN 交织（序列 per 实例）；器件 opcode 顺序；
 控制器槽管理（在 `usb_msc.c`）。
- **调用者**：`ftl_host_group_drain` 在读 / 写子操作路径最前面各试一次；每 die 后端服务
 **序列收尾**步每轮调 `ftl_cache_seq_close_step`。

#### 3.16.3 结构与约束

`ftl->dev->cache_stream.seq` 承载设备级序列状态，`ftl->cache_stream.rd/wr` 承载检测器：

| 字段 | 含义 |
|---|---|
| `kind` | READ / WRITE / NONE |
| `active` | 设备侧序列打开（START 已发、END 未发） |
| `draining` | 读序列已放弃但命令仍在飞：准入控制继续关到所有者组在飞归零；超过 `FTL_CACHE_SEQ_DRAIN_STALL_MS` 强制放锁并留 WRN（命令卡死兜底） |
| `owner_submit` | 序列所有者正在提交窗口（准入控制旁路） |
| `break_requested` | 非所有者提交被准入控制拒绝 ⇒ 请 service 收尾序列 |
| `close_requested` | 写序列需要**有序收尾**（LBA 不连续 / 空闲 / flush / 前台等待） |
| `closing` | 填充页（dummy page）已在飞：准入控制继续关，新窗口等待 |
| `owner_gi` / `next_lba` | 最近持有序列的组 / **续序列的唯一判据** |
| `wr{unconf,head,count}` | 写序列的逐页确认 FIFO（深度 `FTL_CACHE_SEQ_RING`） |
| `copy{job,head,count,inflight,batch}` | 页拷贝流水：每页一个拷贝 job，最多 `FTL_CACHE_COPY_DEPTH` 个排队；命令侧 `copy_state` 在 READY 前禁止 encode |
| `stream_{rd,wr}` | 顺序流检测器：`last_end` / `run` / `active` |

已定决策：

| 决策 | 原因 / 说明 |
|---|---|
| 控制器对所有写段**提交即回执** | 主机命令完成不再依赖最后一页的 FAIL_CACHE ⇒ 设备序列可跨命令 |
| 写失败 = **deferred error**（下一条命令上报） | 已回执命令的 CSW 无法改写；主流写缓存语义（无自定义 sense，用"下一条命令失败"近似） |
| 序列延续只看 `next_lba` | host 传输段 / 命令身份都不是 FTL 语义边界 |
| 主动断点 = Journal 顺序页写满（508 条 → 504 整 pair） | 顺序序列占用 plane cache 寄存器，元数据只能在断点落盘；页可跨命令续用 |
| 填充页（dummy page）收尾 | 器件没有"无数据 END"；用一个不映射的零页给最后一页提供 FAIL_CACHE 结算点（≤每 252 KiB 一次） |
| 读序列同样跨命令 | LAST 只在物理/region 断点 / 命令尾不足一对 / D4；放弃不发 LAST。⚠ 同步主机（等 `complete_flag` 才发下一条）在序列挂着期间会多等空闲守卫 1 s —— 见 （本仓信息项，目标主机 USB 不受影响） |
| 后台元数据被准入控制但不置 `break_requested` | 否则序列退回逐窗口长度 |
| 后台提交 deadline 在「序列打开 **或** 主机组在飞」时挂起 | 主机持续提交时 FC 池/SQ 占满是预期等待；不让后台把 CP/L2P 写回/迁移每 10 ms 中止一次（否则元数据永远排不上队 → 写确认待入账超时 → host 写失败）。`mig_job_wait`（等外部命令）不适用 |
| FC 不加序列句柄 | 只用 FC 现有链 + FTL 准入控制 |

易错点：

- **deferred error 的归属**：写段失败时那条命令的 CSW 已经发出；错误必须留到**下一条**
 能承载状态的命令，不能对已回执命令补发状态。
- **填充页（dummy page）的 FIFO 语义**：它不映射任何页；完成时只用 `FAIL_CACHE` 结算 FIFO 里的
 最后一页（`NAND_FAIL` 是 padding 页自身，忽略）。理论上 FIFO 只剩 1 页（更早的页已由
 各自后继命令结算）；代码对 >1 做防御性按失败结算。
- **padding 页落在新块 page0**：成功必须 `alc_super_open_note_page_programmed`（否则
 `alc_super_open_room` 恒 0，后续窗口全被拒）；失败关 hot SB（与 cache 成员失败同口径）。
- **命令边界不是断点**：`cmd_remaining` 只用来判"命令尾不足一个 pair"（提前收尾，
 避免尾段还要 padding）；命令尾 不再结束序列。
- **`owner_submit` 是准入控制唯一旁路**：填充页（dummy page）由 service 提交，也要临时置位。
- **「提交完」≠「序列结束」**：读序列的 `draining` 不变量不变。

**① 序列状态与准入控制**

```mermaid
flowchart TD
 I["IDLE：准入控制开"] -- "开窗口（检测器判为顺序流）" --> W["WINDOW_OPEN：active=true，准入控制关（owner_submit 旁路）"]
 W -- "窗口尾 MORE：跨窗口 / 跨传输段 / 跨命令继续" --> W
 W -- "页满 / block 头 / 命令尾不足一对（数据页 END）" --> I
 W -- "读：LAST，或放弃（无 LAST）" --> D["DRAINING：准入控制关到排空"]
 W -- "写：无新数据（空闲 / LBA 不连续 / flush / 前台等待）" --> P["PADDING：提交零页 END，closing=true"]
 P -- "FAIL_CACHE 结算最后一页" --> I
 D -- "所有者组在飞归零 / 1 s 守卫" --> I
```

**读图要点**：序列键是 next_lba；断点在页满/不连续/空闲/flush；准入控制归属独占。

**关键参数**：顺序流门槛 64 LBA（`FTL_STREAM_MIN_LBAS`）；cache 读最少 2 pair（`FTL_CACHE_READ_MIN_PAIRS`）；cache 写最多 4 页（`FTL_CACHE_WRITE_MAX_PAGES`）；页拷贝 job 环 8、超时 100 ms（`FTL_CACHE_COPY_DEPTH` / `FTL_CACHE_COPY_TIMEOUT_MS`）；顺序流映射页 508 条/页（`JRN_SEG_ENTRIES_PER_PAGE`）；序列 ring 16（`FTL_CACHE_SEQ_RING`），空闲 1 s、drain stall 1 s（`FTL_CACHE_SEQ_IDLE_MS` / `FTL_CACHE_SEQ_DRAIN_STALL_MS`）。

#### 3.16.4 流程（读序列）

```text
① 组收到读（g->next 处）→ ftl_cache_read_try
② 开序列条件：检测器判为顺序读 + 请求起点 pair 对齐 + ≥2 个 pair
③ 预加载 lba 与 lba+511 所在 region（≤2 行）**+ 下一个全局 region**
 （`lba_next_region_base` + `l2p_region_prefetch`：best-effort，自带
 thrashing / 在飞 / FC 预算节流，不驱逐脏行、不挤 host load；序列期间 L2P
 加载受准入控制，所以只在 START 前做。序列上限 128 pair = 2 个 region，预取只有一段：
 再下一个 region 靠 lookahead 安全降级——未驻留就在边界 LAST）
 末窗口 lookahead 只查 8 条 LBA 驻留
④ 收集：两 plane 同页，且下一对是**同 block 的 page+1** 或**两 plane 都跨到 block+1
 的 page 0**；每窗口上限 FTL_CACHE_READ_MAX_PAIRS
⑤ 末 pair lookahead：下一 pair 仍在**本实例的键空间**（归属/范围）、region 驻留且物理
 连续（同 ④ 的两种形态）⇒ 本窗口 MORE，否则 LAST。**命令边界不在这里**
⑥ 建链：START(45) / SEQ(46) / LAST(47)，整批批量提交
⑦ 收尾：end_seq（物理断点 / D4 / 命令尾不足一对 / **单段上限 128 pair**）⇒
 active=false 且 draining=true；否则 active=true 等下一段（下一段起始 LBA 必须等于
 next_lba，可跨 host 命令、可跨物理 block）
⑧ 放弃：方向不同 / 续接点不符 / 空闲 1 s ⇒ 只清 RAM，**不发 LAST**
```

器件语义（+ MT29F4G08 datasheet 的 "Read Cache
Operations" / "Two-Plane Read Cache Operations" 节；链接见 `docs/reference/README.md`）：
`31h` **不带地址**，输出的是器件内部自增取到的下一页；自增到 block 末页后进入**下一个
logical block 的 page 0**（同 die；禁止跨 die/LUN）。所以「物理连续」= 同 block page+1 或
两 plane 同时 block+1/page0，两者都要判。序列期间元数据提交被准入控制，旧页不会被擦 ⇒
预取页内容仍等于当前映射内容；窗口内 `collect + submit` 无泵插入。

设计结论：段长受**物理不连续**限制（分配器按动态 WL 选块）；128 pair 上限与 region 边界不是限制。实测数据见验证文档。

```mermaid
sequenceDiagram
    autonumber
    participant H as Host / group
    participant S as cache 序列
    participant L as L2P cache
    participant F as FC
    participant N as NAND
    H->>S: 读请求（drain 起点）
    S->>S: 检测顺序流 + pair 对齐
    S->>L: 预载当前 / 下一 region
    S->>S: 收集两 plane 同页 / 跨 block
    alt 下一 pair 物理连续
        S->>F: START / SEQ 批量提交
    else 物理断点或命令尾
        S->>F: 追加 LAST
    end
    F->>N: cache read 45h/46h/47h
    N-->>F: 数据
    F-->>S: 完成
    S-->>H: 拷回 / 组完成
```

**读图要点**：读序列同样跨命令；断点看物理连续与 next_lba；预取只在 START 前做。

**失败/回退**

- 读命令级失败（UNC / CRC / META / TIMEOUT）→ 逐页上报组 `IO_ERROR`、序列关闭；RR 不介入；该页不可用。
- 请求不足 2 个 pair → 回退普通读。

#### 3.16.5 流程（写序列）

```text
① 开序列条件：检测器判为顺序写 + 请求起点 pair 对齐 + ≥1 个 pair（块尾 1..3 页也要能
 开序列续上）+ wbuf 空闲 + 无普通写确认在飞 + 上一段 cache 页全部确认 + Journal 序列开始成功
② Journal 序列开始(lba, need)：若顺序页还有空间且 lba == base + 已填条数 ⇒ **跨命令续用**，
 不刷页；否则刷出旧页并切新顺序页（元数据落盘的唯一时机）
③ 预加载窗口 region **+ 下一个全局 region**（`lba_next_region_base` +
 `l2p_region_prefetch` best-effort：跨 region 续接的配套；序列 ≤ JSEG 页容量
 63 pair < 64 pair/region，最多跨一个）；
 窗口大小 = min(remain, block 剩余, 4 页, ring 余量, **顺序页剩余**)
 （block 剩余只用于**窗口 clamp**——一次构建不跨 SB，保 `alc_super_open_rewind_pair`
 的回滚前提；**序列本身跨 block**：窗口吃干当前 SB 后，下一个窗口由 `alloc_pair`
 关旧块、开新块后继续同一序列。`alc_super_open_room_seq` 的语义：**新块允许由
 本序列自己打开**，新块 page0 计入本序列；page0 尚未确认时本序列可继续写 page>0——
 有序管线保证 page0 失败会中止其后所有页，rebuild 的 page0 空白捷径不被击穿）
③b 页数据搬入：每个 cache 页从 host/上游字节缓冲搬到连续 FC 页缓冲 run。优先走
 异步 2D mem2mem，拷贝 job 按窗口排队；命令的 copy_state 在 READY 前为 PENDING，
 FC 不得 encode。连续 run 不可得时回退 FC 自申请 + CPU 拷贝；队列满回退 CPU 拷贝。
 拷贝源必须稳定到对应 job 完成；源可缓存时按 32 B 边界 Clean（未对齐覆盖整 cache line）。
 DMA 错误 / 超时 ⇒ 整批命令置 ERROR，按写失败结算，不能跳过拷贝继续编程。
④ 命令：首窗口首条 49（FIRST）/ 中间 44（15h）/ 断点末条 48（10h）
⑤ 逐页结论：第 i 页的结论由第 i+1 条命令的 FAIL_CACHE 给出；末页由 END 的 FAIL 给出
 （与 block 无关：跨 block 的下一对同样给出上一页的 FAILC）。结论落在
 `cache_stream.seq.wr` 的**结论游标**（pend_idx）上，不是队头——确认可能背压滞后，
 队头会停在「已证明、等确认」的页（见 §3.16.5「volatile write cache」）
⑥ **早回执**：页在**自身命令完成**时就结算子操作（组完成 ⇒ host 可见完成），
 不再等下一命令的 FAILC；组完成与确认/证明解耦
⑦ 确认路径：cache 页走 JSEG 顺序页（jrn_seq_is_ready + jrn_append_seq，4B/条隐式 LBA），
 由 `ftl_cache_write_confirm_step` 每轮 service 按提交序推进（背压 = 下轮再来）
⑧ 断点（在**数据页**上 END）：
 · Journal 顺序页写满（本窗口吃干剩余空间，≈63 pair / 252 KiB）
 · 命令尾不足一个 pair（用 cmd_remaining 提前收尾，尾段走 wbuf）
 · D4（前台提交被准入控制拒绝）
 · **收尾块时分配器开不出新块**（`alc_super_is_openable` 为 false）：保持序列打开会让
  准入控制挡住 GC、填充页（dummy page） 也无页可分配 ⇒ 退回旧语义在 block 边界 END
 · 物理 block 边界**不是**断点：44/48h 每条自带地址（datasheet §5/§6）
⑨ 有序收尾（没有数据页可 END 时 → **填充页（dummy page）**）：
 LBA 不连续 / 下一命令方向不同 / 空闲 1 s / flush / 前台等待
 ⇒ service 提交一个**不映射的零页**（页头 META=UNKNOWN）作为 48h，
 用它的 FAIL_CACHE 结算最后一页，然后 active=false。
 ⚠ padding 页落在新 SB 的 page0 时，成功回调必须用**逐 plane 的真实 PBA**
 （`cache_stream.seq.pad_pba[]`）记 page0 屏障：Policy B 下两 plane 块号不同，用
 `pba_with_plane(plane0, 1)` 推导会让 plane1 的屏障永久漏记
⑩ 失败：任一错误位 ⇒ 中止序列；器件**已证明**的页保留（正常确认并弹出），
 其余未证明页按 IO_ERROR 结算、关 hot SB；FAILC 落点页立即把其 region 置 degraded；
 **deferred error** 由控制器在下一条命令上报
⑪ 读可见性：已编程、尚未确认的页由**读覆盖层**直读刚编程的 PBA（不等 L2P 确认）；
 已判失败、撤销未完成的页读直接 IO_ERROR（绝不返回可疑页内容）
```

**页数据拷贝流水（cache 写）**

```mermaid
flowchart LR
    H["host / 上游字节缓冲"] --> Q["copy job 环<br/>每页一个 job"]
    Q --> D["2D mem2mem<br/>32 B 边界 Clean"]
    D --> B["FC 连续页缓冲 run"]
    B --> S{"copy_state == READY?"}
    S -- 否 --> W["命令保持 PENDING<br/>FC 不 encode"]
    S -- 是 --> E["FC encode / NAND program"]
    D -- "DMA error / timeout" --> F["整批 ERROR<br/>命令按写失败结算"]
    Q -- "队列满 / run 不可得" --> C["CPU 拷贝回退"]
```

读图要点：源缓冲生命周期覆盖 copy job；拷贝流水只搬数据，不改变序列键（`next_lba`）
或 FAILC 结论顺序。

```mermaid
sequenceDiagram
    participant C as cache 写窗口
    participant Q as copy job 环
    participant D as 2D mem2mem
    participant F as FC 命令
    C->>Q: 入队一页，命令 copy_state=PENDING
    C->>C: 继续构建/下发后续窗口（≤队列深度）
    Q->>D: 启动队头拷贝
    D-->>Q: DMA DONE / ERROR
    Q->>F: READY（或整批 ERROR）
    F->>F: encode / NAND program
    Note over Q,D: 单通道 2D 一次只跑一个 job；重叠的是 CPU 构建与 DMA，不是多个 DMA
```

读图要点：拷贝完成前 FC 不得 encode；DMA 错误按整批写失败结算；队列只重叠
CPU 构建与一次 DMA，不并行多个拷贝。

**volatile write cache（早回执）**

写段的 CSW 不再等「上一页被证明」：页命令完成即入表并结算组。代价是三条新语义，
必须一起看：

| 问题 | 处理 | 依据 |
|---|---|---|
| 已回执但未确认的页，读怎么看到新数据 | 读路径在 `wb_read` 之后、`l2p_read` 之前查「已编程页表」，命中直读该页 PBA；cache 读批量对含未确认 LBA 的 pair 判不可批量 | |
| 后来 FAILC 判失败怎么办 | 撤销该页（Journal + L2P `NAND_PBA_INVALID`）、**立即**置 region degraded、粘性 deferred error；撤销完成前的读也报 IO_ERROR | |
| flush 什么时候算完成 | 等「已编程页表」全部证明并确认进 L2P（`write.count == 0`）**且没有在飞成员**（`write_inflight == 0`，页在完成时才入表）+ Journal/L2P/wbuf 空闲 | / |

**在飞成员计数（`write_inflight`）**：页在**完成时**才入表 ⇒ 只数 `write.count` 会把「已下发、
仍在 NAND 里编程」的页当成不存在。flush 屏障与「开新序列」都要求它归零；窗口构建
（环余量 / Journal 顺序页余量）也必须把它算进「在飞」，否则完成后集中入表即溢出。

**迟到完成**：序列中止后仍在飞的 cache 命令，完成时会带**序列代号**（`pend_req_s.cache_gen`
vs `cache_stream.seq.gen`）；不一致 ⇒ 只按 IO_ERROR 结算组，页一律不入表、不确认映射。没有这一层，
中止后的迟到页会被确认进 L2P，击穿的 page0 捷径（rebuild 跳过 page0 空白的块）。

**confirmed 不等于 proven**：确认（Journal→L2P→BST）只要页已编程就推进，证明要等下一
命令的 FAILC。两者顺序都按提交序；结论游标（pend_idx）独立于队头，避免「队头已证明、
等确认」时新结论打错页（环排不空 ⇒ flush 超时）。

**控制器配合（双槽 / 早回执）**：chunk k 的尾页要由 chunk k+1 的首条命令确认 ⇒
`usb_msc.c` 用两个槽（volatile write cache）：所有写 chunk（**含末 chunk**）提交后立即
流控回执，主机不等最后一页的 `FAIL_CACHE`；写失败作为 deferred error 由下一条命令上报。
两槽都占用时返回 `TUD_MSC_RET_BUSY`。

**③ 写窗口：逐页 FAIL_CACHE 滞后一页 + 跨命令序列**

```mermaid
sequenceDiagram
 participant H as Host (WRITE N, N+1…)
    autonumber
 participant U as USB MSC
 participant F as FTL cache_seq
 participant N as NAND
 H->>U: 命令 N 的各传输段
 U->>F: 提交即回执（含末段）
 F->>N: 49 FIRST + 44×n …（序列跨命令保持打开）
 U-->>H: CSW success（命令 N 已回执）
 H->>U: 命令 N+1（LBA 连续）
 U->>F: 提交即回执
 F->>N: 44×m …（同一序列，无 START；命令 N 的末页由本窗口首条 FAILC 结算）
 Note over F,N: 顺序页填满 504 条 ⇒ 在数据页上 END；下一次 START 时刷页
 Note over F,N: LBA 不连续 / 空闲 / flush ⇒ 填充页（dummy page，零页）结算最后一页
 Note over F,N: 每页命令完成即早回执（VWC）；FAILC 晚一条命令到 ⇒ 撤销 + deferred error
```

**读图要点**：cache program 批次；FAILC 结论晚一条命令；早回执 + deferred error。

**Journal 顺序映射页**：顺序流的确认条目按提交序到达，LBA = `base_lba + 下标`，每条 4 B
`new_pba`。页头 16 B（magic + page_seq + entry_count + block_seq + base_lba）。页**跨 host
命令续用**：START 时若 `lba == base_lba + entry_count` 且剩余空间 ≥ 一个窗口 ⇒ 不刷页。
回放时 `old_pba` 从 L2P 基线现读（与确认路径"完成时重查 L2P"同源）。

**失败/背压**

- 写任一错误位（NAND_FAIL / TIMEOUT / `FC_CMD_STATUS_DATA_ERROR`）→ 序列中止：本页按 `IO_ERROR` 当场结算（尚未回执），其余未证明页按 `IO_ERROR` 结算、关 hot SB；**deferred error** 由下一条命令上报；失败页及其后不确认，已回执命令的 CSW 不改写。
- 写命令的 FAIL_CACHE（判**前一页**失败）→ 前一页标失败 + **整个序列中止**（同一条可疑管线；保住的 page0 捷径）；本页也按 `IO_ERROR` 结算；器件已证明的页保留，失败页撤销 + region degraded。
- 已回执页后来被判失败 → 撤销：Journal + L2P 写 `NAND_PBA_INVALID`；region **立即**置 degraded；读该 region 的未映射 LBA / 失败页覆盖的 LBA 报 `IO_ERROR`；主机可见地失败（不是零填、不是旧数据），同 region 其它未映射 LBA 也报错（已知取舍）。
- 填充页（dummy page）失败 → 最后一页按 `IO_ERROR` 结算；关 hot SB；该页映射不确认（deferred error）。
- 盘满：padding 页也分配不到 → 放弃序列（未确认页 `IO_ERROR`、关 hot SB、deferred error），放开 L2P 让 GC 回收；未确认页映射丢失（±1 页）。
- 页拷贝 DMA 错误 / 超时 → 本窗口命令置 `COPY_ERROR`，FC 不 encode；按写失败结算，整批中止；该窗口数据不编程，host 走 deferred error 路径。
- deferred error 被下一条命令取走 → 该命令 CSW 失败一次；主机重试；失败写的数据丢失，无 sense 指明 LBA（本仓近似）。
- 请求不足窗口 → 回退 wbuf 写。
- 顺序页预留失败 / 页满 → 本窗口 END（页满断点）。
- 空闲 / LBA 不连续 / flush → 填充页（dummy page）有序收尾。

#### 3.16.6 结构（不变量与禁止项）

| 约束 | 原因 |
|---|---|
| 窗口提交完置 `draining`（读），准入控制在 `active`/`draining`/`closing` 期间都关闭 | 器件管线未走完时插入别的命令会劈开序列 |
| 写序列**不得 abort** 于有序收尾路径（空闲 / LBA 不连续 / flush） | 写段已对 host 提前回执；abort 会把已确认数据当错误丢弃。只用填充页（dummy page）收尾。**唯一例外**：无空闲页、连 padding 页都分配不到时（盘满），为避免「序列准入控制 ↔ GC 等 Journal 容量」互相等待，放弃序列（未确认页 IO_ERROR + deferred error），让 GC 能跑 |
| 填充页（dummy page）必须落在**数据页**上（零页也是页），且其 `NAND_FAIL` 不映射 | 器件没有无数据 END；padding 页不被 L2P 引用 |
| padding 页成功且为 page0 ⇒ 记 `page0_programmed`；失败 ⇒ 关 hot SB | 否则 allocator 的 `alc_super_open_room` 恒 0 / 继续写可疑块 |
| 序列延续只看 `next_lba`，与 SCSI 命令身份 / 传输段边界无关 | 命令末尾由 `cmd_remaining` 单独表达（尾段提前收尾） |
| 序列只在 pair 对齐的 host 段上开启 | 段长是 pair 整数倍；未对齐命令的跨段续接点必然对不上 |
| 顺序页专用于顺序流；普通条目遇到它就刷页换页（空页也刷） | 顺序条目不携带 LBA，混装会破坏隐式坐标 |
| 顺序页 `base_lba` 由首条确认落定 | 确认按提交序到达；上一段尾页的迟到确认不能与 START 冲突 |
| 读序列放弃不发 LAST | 放弃时下一页 PBA 未知；新 START 重置 |

#### 3.16.7 失败语义

失败分支已并入 §3.16.4 / §3.16.5 的对应步骤；本节不再单列表格。

#### 3.16.8 端到端分层限制表

| 层 | 实际值 | 依据 |
| --- | --- | --- |
| host 驱动 | ~57 KiB / 命令（板端 3.58 × 16 KiB） | 板端 `wr chunk calls / sw starts`；具体驱动参数未在仓内查证 |
| USB | 16 KiB / 传输段 | — |
| 控制器 | 段边界不截断序列；末段也提前回执 | `hil_design.md` §6.6 |
| FTL 窗口 | 4 pair / 窗口 | `cache_batch.h` |
| **FTL 写序列** | **≈63 pair = 252 KiB / 段**（页可跨命令续用；block 边界不是断点） | `jrn_seq_room` |
| **FTL 读序列** | **128 pair = 512 KiB / 段**（31h 可跨 block，同 die） | `cache_batch.h` `FTL_CACHE_READ_MAX_RUN_PAIRS` |
| FTL 序列（收尾） | LBA 不连续 / 空闲 / flush 时 +1 零页 | §3.16.5 |
| 器件 | 断点必须在窗口末条 | `onfi_1_0.h` 15h/10h |

**验收判据（上板）**：
- 写：`info` 的 `cw=… sw=starts/page_ends pc=pad_closes jf=journal_page_writes`；
 `cache_stream.wb_pages / cache_stream.wb_starts` 在**跨 region 预加载 + 跨 block 续写**后应接近 63
 （JSEG 页容量仍是硬上限）；`wr − cw pages`（wbuf 页数）应接近 0（块尾页不再回退 wbuf）；
 `pc` 只随 LBA 不连续 / flush 出现（少量）；`jf` 应接近 pairs/63——块尾 wbuf 页走普通
 Journal 条目（`JRN_PAGE_LBA`）会先把当前 `JRN_PAGE_SEG` 页冻结，块尾页进序列后该页才能填满。
- 读：`cr=batches/pairs/starts/declines/fallbacks`，`pairs/starts` 应显著大于改前的
 ~32 pair（跨 region 预加载 → 跨 block 续写；受 128 pair 单段上限与 region 驻留限制，
 预期 65~128）。跨命令、跨 block 不断。
- **WAL 次序**：`info` 的 `cw=` 行 `wd=`（映射区间写回被 WAL 闸门退让的次数）
 应 >0（证明闸门在真实路径上生效）；GC 压力 + 掉电后 `dng=0`、`rrab=0`、verify 0 错误。
- **未上板前不得声称"流式已达成"**。

#### 3.16.9 设计取舍

选择：设备 cache 序列 + 早回执 + 填充页（dummy page）。主要替代：逐命令提交或不做序列。
差异：FTL 构链、FC 执行 chain；早回执 + deferred error 近似。完整论证见架构文档 §9.15。

#### 3.16.10 常量与阈值

本节的常量值已内联到正文；集中清单见 §7.A。

<a id="s4" name="s4"></a>

## 4. 端到端场景

> 支撑摘要：P2 写路径、P3 元数据、P6 一致性。

> 本节把 §3 的模块串起来。每个场景给：**触发条件 → 时序/流程 → 状态变化 → 失败分支**。
> 图中节点省略了错误处理，失败分支在每小节末尾的表里列。

<a id="s4-1" name="s4-1"></a>

### 4.1 首次上电 / 介质版本不匹配 → 格式化

**触发**：`ssd_ftl_boot` 调 `pfr_media_check_format`；判据来自
`cp_media_status_probe` 的四态：

| CP 介质状态 | 判定 |
|---|---|
| `CP_MEDIA_CURRENT` | 不格式化，正常启动 4.2 / 4.3 |
| `CP_MEDIA_NO_RECORD`（空片 / 上次格式化中断） | 需要格式化 |
| `CP_MEDIA_VERSION_MISMATCH` | 需要格式化（介质布局版本变化） |
| `CP_MEDIA_IO_ERROR`（CP 池读不通） | **拒绝格式化**，`FTL_ERROR`，停止启动 |

```mermaid
flowchart TD
 A["上电实例初始化完成"] --> B["pfr_media_check_format"]
 B -- "CURRENT" --> C["正常启动 4-2 4-3 节"]
 B -- "NO_RECORD / VERSION_MISMATCH" --> D["pfr_media_format"]
 B -- "IO_ERROR" --> H["拒绝格式化 / 启动失败"]
 D --> D1["bbt_format_erase 阶段①：置 FORMAT_IN_PROGRESS + bbt_store"]
 D1 -- "save 失败" --> H2["中止（不擦用户块）"]
 D1 --> D2["阶段②：擦除 BBT 池之外的块，失败标 BAD"]
 D2 --> D3["阶段③：best-effort bbt_store 并入新 BAD"]
 D3 --> D4["md_init 复位 Directory"]
 D4 --> D5["写初始目录检查点 + cp_initial_record_write（块元数据 + 磨损 + Header）"]
 D5 --> D6["CP 读回成功 ⇒ 清 FORMAT_IN_PROGRESS 并落盘（提交点）"]
 D6 --> E["后续正常启动"]
```

**读图要点**：介质三分支；先 BBT 后擦；FORMAT_IN_PROGRESS 到 CP 落盘才清。

**状态变化**：

| 对象 | 变化 |
|---|---|
| BST | 除 BBT 池外的块被擦除；擦除失败标 BAD |
| BBT | 先追加当前坏块图（带 `FORMAT_IN_PROGRESS`），擦除后再追加新 BAD；BBT 池旧 record 保留，新 record 以更高 sequence 胜出 |
| Directory | 固定层重建，动态层清空 |
| Checkpoint | 写一条当前版本、`sequence=1` 的**完整 21 页 record**：4 页 per-block metadata + 16 页磨损快照 + Header（Header 最后 commit）。首次掉电可用这份快照 + journal 恢复，不再 full metadata rebuild |
| Journal | `jrn_init` 的初始游标；环形块已被擦 |

**失败分支**：

- 阶段① save 失败 ⇒ 直接返回 `FTL_ERROR`，不擦任何用户块。
- 擦除失败 ⇒ 该块标坏；格式化继续。
- 擦除之后的任一步失败（`format --verify` 的 BBT 落盘、目录检查点写入、`cp_initial_record_write`、
 CP 读回）⇒ 保持 `FORMAT_IN_PROGRESS` 并返回 `FTL_ERROR`；下次开机会再次格式化
 （`cp_media_status_probe` 继续返回 `NO_RECORD`，中断的格式化可续做）。
- 复位/掉电发生在「擦除完成、CP 落盘之前」⇒ 同上，下次开机自动续做，
 **不会**停在「有 BBT、无 CP」的 `IO_ERROR` 状态。
 完整 initial CP 的块/磨损页在 Header 之前写；任一分页失败都不会留下有效 record。
- 旧介质上由旧固件写出的空 initial CP（`block_word_count=0`）仍走 clean-start 的
 initial-CP 快速路径（跳过 full metadata rebuild + carve）；新 format 写出的完整快照
 则走 `restore → probe → pfr_boot_carve_pools`。
- 单 die 介质版本 = BASE，与旧介质兼容（不误格式化）；多 die 版本 = bit31 | die 数 + topology 哈希，拓扑变化 ⇒ 版本不符 ⇒ 格式化。

<a id="s4-2" name="s4-2"></a>

### 4.2 干净启动（clean start）

**触发**：有当前版本 Checkpoint，且
`ring.page_seq + ring.entry_count <= cp.journal_sequence`（Journal 已全部落入 L2P）。

```mermaid
sequenceDiagram
 participant B as boot
    autonumber
 participant J as Journal
 participant C as Checkpoint
 participant A as Allocator
 participant L as L2P cache

 B->>J: jrn_page_scan_latest 只读
 B->>C: cp_pool_find_latest
 C-->>B: Header 池游标
 B->>C: cp_block_table_load
 alt 块元数据快照有效
  C-->>B: block_words
  B->>A: pfr_restore_blocks（PFR 内部 static；先全量校验再应用）
  B->>L: 按 CP region_bitmap 逐 region 预载 F4
  B->>A: probe_blocks 池块 page0（PFR 内部 static）
  B->>A: pfr_boot_carve_pools（PFR 内部 static）
 else 快照无效
  B->>A: reset → full metadata rebuild（认领写过块）→ carve（只入池 state==NONE）
 end
 B->>A: Spare 补池（Free → Spare，逐 plane）
 B->>J: Journal 续跑 floor 为 cp_seq
 B-->>B: Controller 到 Ready
```

**读图要点**：快照优先；clean 也 probe 池块；失败走 rebuild。

> **PFR 公开边界**：公开头只保留 `pfr_media_check_format` / `pfr_media_format` /
> `pfr_boot_recovery` 三个顶层入口；fresh / clean / power-failure 子流程与 full metadata rebuild 原语
> （restore / probe / pfr_boot_carve_pools / reset / page_is_blank / scan_write_pointer /
> close_block / carve / rebuild_closed_sb_list）全部为 `static`。

**状态变化**：

| 对象 | 初始状态 |
|---|---|
| L2P cache | 空（INVALID）；按需加载 |
| BST | 来自块元数据快照（state/valid/temp/池归属）；OPEN→CLOSED |
| Free/OP/Spare | 由 `pfr_boot_carve_pools` 按快照重建 |
| Closed 列表 | 快照恢复；退化单 plane 条目 |
| Journal | 写指针接回最新页之后；序号 ≥ cp_seq |
| Directory | 从目录检查点池加载（§3.6） |

⚠ **clean 也要 probe 池块**：本仓无关机 journal flush，“末页丢失”与干净关机在介质上
不可区分。probe 只读池块 page 0，成本可控。

**失败分支**：快照 CRC 失败/不一致 ⇒ reset → full metadata rebuild → carve（顺序不可颠倒：carve 只把
`state == NONE` 的块入池，否则写过块会同时是池成员与 Closed 条目）；full metadata rebuild 中读失败 ⇒ 跳过该块。

<a id="s4-3" name="s4-3"></a>

### 4.3 掉电恢复（power-failure start）

**触发**：有 Checkpoint，但 Journal 有 `page_seq + entry_count > cp_seq` 的页。

```mermaid
sequenceDiagram
 participant B as boot
    autonumber
 participant A as Allocator
 participant J as Journal
 participant L as L2P cache
 participant P as Pools

 B->>A: pfr_restore_blocks 若快照有效
 B->>J: jrn_replay cp_seq
 J->>J: 第一遍收集晚于 cp_seq 的页
 J->>L: 第二遍按 page_seq 与 entry_idx 应用
 J->>A: block_ctx new 加一 old 减一
 B->>L: F4 按 region_bitmap 逐 region 预载
 B->>A: probe pfr_boot_carve_pools → Spare 补池
 alt 任一步不一致
  B->>A: reset → full metadata rebuild → carve → Spare 补池
 end
 B->>J: Journal 续跑 floor 为 cp_seq
```

**读图要点**：回放 post-CP 增量；必须覆盖跨页；失败 scoped 或 rebuild。

**状态变化**：

| 对象 | 变化 |
|---|---|
| L2P cache | 回放写入的行标 DIRTY；其余空 |
| BST.valid_count | 回放按 `new/old` 增量维护；TRIM 只减 old |
| Closed 列表 | 快照恢复或 full metadata rebuild |
| Journal | 回放完后 resume；写指针在最新页之后 |

**失败分支**：

- 某页读失败 ⇒ 跳过该页，继续其余页（该页条目丢失）。
- 回放 materialize 回调（`pfr_materialize_pba`）的 PBA 非法（越界 / ch-ce-lun 与拓扑不符）或 valid 下溢 ⇒
 `block_ctx.ok=0`，块元数据回退 full metadata rebuild。
- full metadata rebuild 中某块读失败 ⇒ 跳过；该块数据不可恢复。

⚠ **回放必须覆盖所有 `page_seq > cp_seq` 的页**，不能只回放最大一页；跨多页掉电时
其余条目会静默丢失。

<a id="s4-4" name="s4-4"></a>

### 4.4 主机读

> 拆分顺序、中间缓冲与物理落点见 §4.10。

**入口**：host 读入口。

```mermaid
sequenceDiagram
    autonumber
    participant H as Host / HIL
    participant D as group drain
    participant W as wbuf
    participant L as L2P
    participant P as pending
    participant F as FC
    participant R as RR
    H->>D: 读请求
    D->>D: 校验建组
    loop next < total
        D->>W: 窗口内命中？
        alt 命中
            W-->>D: 拷出 1 LBA
        else 未命中
            D->>L: l2p_read
            alt FTL_AGAIN（LOADING）
                L-->>D: 下轮重试
            else 未映射
                L-->>D: 零填充
            else 得到 PBA
                D->>P: 登记 pending
                D->>F: 提交读命令
                F-->>D: 完成 / 错误位
                alt 错误位
                    D->>R: 托管给 RR
                end
            end
        end
    end
    D-->>H: 组完成 / IO_ERROR
```

**读图要点**：L2P miss 异步加载；错误位转 RR。

**状态变化**：

| 对象 | 读命中 | 读 miss | 未映射 |
|---|---|---|---|
| cache 行 | `access_count++` / `fresh` 消费 | `LOADING → CLEAN` | 不涉及 |
| pending | 登记/释放 | 登记/释放 | 不登记 |
| BST | `read_count++`（数据页） | 同左 | 无 |
| Journal/L2P | 无 | 无（load 只读） | 无 |

**失败分支**：region 加载失败 ⇒ 行 CLEAN + 全 INVALID（视为未映射）；读命令错误位（DATA / META）⇒ RR；
组连续 8 轮无进展 ⇒ 弃未下发子操作并报 IO_ERROR。

<a id="s4-5" name="s4-5"></a>

### 4.5 主机写

> 拆分顺序、中间缓冲与物理落点见 §4.10。

**入口**：host 写入口。

```mermaid
sequenceDiagram
 participant H as Host
    autonumber
 participant F as host 写入口
 participant W as wbuf
 participant A as Allocator
 participant N as NAND
 participant C as completion
 participant L as L2P cache
 participant J as Journal

 H->>F: req 请求
 F->>F: 校验建组
 F->>W: wb_append 按窗口
 alt 窗口切换 / 页满 / 空闲
  W->>A: 成对分配 HOT
  A-->>W: new_pba plane
  W->>N: PROGRAM 单双 plane
  W->>C: 清 wbuf 提交成功后
 end
 N-->>C: 完成
 C->>C: ftl_host_io_op_callback
 alt 写成功且非中间页
  C->>L: 第一遍 ready 页对 + Journal 预留(n)
  alt region 未就绪或 Journal 容量不足
   C->>C: 待入账 WRITE_CONFIRM 下轮 ftl_confirm_service
  else 就绪且已预留
   loop 每个有效 CW
    C->>J: jrn_append
   end
   C->>L: l2p_entries_write 批量
   loop 每个有效 CW
    C->>C: valid_count 新加一旧减一
   end
   C->>J: jrn_watermark_update
   C->>C: total_writes 加一
  end
 else 写失败
  C->>A: 关闭 Hot SB（alc_super_close）
  C->>C: 标坏失败 plane 块
  C->>C: L2P 不动为回滚
 end
```

**读图要点**：两遍式 ready/apply；失败关 SB、L2P 不动。

**状态变化**：

| 对象 | 变化 |
|---|---|
| wbuf | 累积窗口；flush 成功后清空 |
| BST | 新位置 `valid_count +1`；覆盖写旧位置 `-1`（旧块 BAD / count==0 时跳过：`ftl_block_sub_valid_if_live`） |
| L2P cache | 行 `CLEAN/DIRTY → DIRTY`；全局 region 脏位置位 |
| Journal | 追加条目（或同 LBA 合并） |
| Journal 水位 | 85% 设 `checkpoint_needed`；95% 设 `emergency` |

**失败分支**：

- 分配不到页 ⇒ 紧急 GC + `FTL_AGAIN`；数据仍在 wbuf。
- 提交失败 ⇒ 保留 wbuf，下轮重试。
- PROGRAM 失败 ⇒ 关 SB + 标坏；L2P 不动（旧数据仍可达）。
- L2P region 未就绪 ⇒ 待入账 `PENDING_OP_WRITE_CONFIRM`；`ftl_confirm_service` 下轮重试，不重复记账。
- Journal 容量不足 / 页写在飞 / 换块待擦 ⇒ Journal 预留返 `false` ⇒ 同样待入账
 `PENDING_OP_WRITE_CONFIRM`；confirm 内**不同步**刷 Journal，由 `jrn_handle` 异步推进后再重试。

<a id="s4-6" name="s4-6"></a>

### 4.6 L2P 脏 region 回写与 Directory commit

**触发**：CLOCK 驱逐、后台 L2P flush、`ftl_flush`（HIL）、Checkpoint 的
`CP_FLUSH_REGIONS`。

```mermaid
sequenceDiagram
 participant S as 触发者
    autonumber
 participant C as L2P cache
 participant D as Directory
 participant A as Allocator
 participant N as NAND

 S->>C: l2p_flush_kick
 C->>C: 非 DIRTY 已在 FLUSHING 则返回
 C->>C: inflight.flush 达上限则 FTL_AGAIN
 C->>D: md_slot_pair_append
 alt 当前日志块剩余 ≥ 2 页
  D-->>C: 两 plane 各一页 PBA（主/备）
 else 剩余不足 2 页
  D->>D: 登记 l2p_live 为 0 的 LOG 块到 reclaim.bitmap（不擦）
  D->>A: alc_op_alloc_log_block
  A-->>D: 新块
  D-->>C: 新块 page 0 PBA
 end
 C->>C: state 为 FLUSHING
 C->>N: 写主副本页异步
 N-->>C: 完成
 C->>N: 写备副本页异步（主成功后串行）
 N-->>C: 完成
 alt 两份都成功
  C->>D: md_commit_region(MD_COMMIT_PAIR)
  D->>D: 更新 region 的主/备 pba, l2p_live 增减, dirty
  C->>C: state 为 CLEAN, 清全局脏位
 else 任一副本失败
  C->>C: state 为 DIRTY, Directory 不登记
 end
```

**读图要点**：pair 槽预留；主备串行写；两份成功才 commit。

**状态变化**：

| 对象 | 成功 | 失败 |
|---|---|---|
| cache 行 | FLUSHING → CLEAN | FLUSHING → DIRTY |
| Directory entry | 指向新 PBA | 保持旧 PBA |
| live 位图 | 旧块 -2 / 新块 +2（每 region 主备两份） | 不变 |
| 全局 region 脏位 | 清 | 保持 |
| 旧日志块 | `l2p_live==0` ⇒ 登记回收目标 | — |

**失败分支**：`md_slot_pair_append` 失败（池空/整理 job 在飞）⇒ 行保持 DIRTY，下轮重试；
写失败 ⇒ 同上；两者都不丢映射（Journal 有记录）。

<a id="s4-7" name="s4-7"></a>

### 4.7 Checkpoint

**触发**：T1 水位 85%/95%、T2 每 1024 次写、T3 10 s 且 Journal 增量 ≥64。

```mermaid
sequenceDiagram
 participant T as 触发者
    autonumber
 participant CP as cp_handle
 participant L as L2P cache
 participant D as Directory
 participant J as Journal

 T->>CP: cp_job_begin
 CP->>CP: 单飞行检查 memset
 CP->>L: l2p_owner_bitmap_snapshot 全局到局部
 CP->>J: 记录 journal_seq job 起点
 CP->>L: CP_FLUSH_REGIONS 逐个任务调用,等 inflight.flush 为 0
 CP->>D: CP_DIR_CKPT_PREP 到可选 ERASE 到 WRITE x8 到 commit
 CP->>CP: CP_HDR_PREP 到可选 ERASE 到 CP_BLOCK_WRITE x4 到 CP_WEAR_WRITE x16
 CP->>CP: CP_HDR_WRITE commit
 CP->>J: CP_TRUNC_PREP 到可选 TRUNC_ERASE 到 commit
 CP->>CP: CP_DONE
```

**读图要点**：CP 起点快照；阶段顺序固定；Header commit 后截断 Journal。

**状态变化**：

| 对象 | 变化 |
|---|---|
| L2P region | 快照内的脏 region 全部落盘 |
| 目录检查点 | 新 record（Directory 全量快照） |
| Checkpoint | 新 Header（含 `journal_sequence`、块元数据 CRC、磨损页 CRC） |
| Journal | 水位标志复位；最旧块预擦 |

**失败分支**：flush 失败 ⇒ 中止，不写 Header；目录检查点分页失败 ⇒ 整条作废；
块元数据/磨损失败 ⇒ 不写 Header；Header 失败 ⇒ 游标仍推进，旧 Header 有效；截断失败只记日志。

<a id="s4-8" name="s4-8"></a>

### 4.8 GC / WL / 预测性迁移

**触发**：GC 水位/紧急/磨损；WL 擦除差值（UBI 模型）；RR 预测巡检。

```mermaid
flowchart TD
 A["timer: mig_eval / mig_wl_eval / mig_predict_eval（10 ms / 5 s / 1 s）"] --> B["选 victim"]
 B --> C["启动迁移 job 拷贝 victim,清 job"]
 C --> D{"valid_total 等于 0"}
 D -- "是" --> E["快到 MIG_ERASE"]
 D -- "否" --> F["MIG_READ 逐页逐 plane 读"]
 F --> G["解 META 得 cw_lba 记 ECC read_count"]
 G --> H["MIG_READ_SETTLE ready 前置反查 L2P 得 cw_bitmap"]
 H --> I{"本页有有效 CW"}
 I -- "否" --> J["page 加一,继续"]
 I -- "是" --> K["MIG_WRITE alloc_pair COLD 写 CW 子集"]
 K --> L["MIG_WRITE_SETTLE l2p_write jrn_append valid 加一或减一"]
 L --> J
 J --> M{"page 等于 64"}
 M -- "否" --> F
 M -- "是" --> N["MIG_FLUSH_JRN 等 journal 空闲 F10"]
 N --> O["MIG_ERASE 逐 plane 擦"]
 O --> P{"post 类型"}
 P -- "FREE GC 或 WL" --> Q["alc_free_push 入池"]
 P -- "RETIRE 预测性退役" --> R["alc_free_remove RETIRED"]
 Q --> S["MIG_DONE 移除 closed 条目计数"]
 R --> S
 E --> N
```

**读图要点**：选 victim→读写→F10→擦；FREE 入池 / RETIRE 退役；失败不擦 victim。

**状态变化**：

| 对象 | 变化 |
|---|---|
| 新页 | 有效 CW 写入；BST `valid_count +1` |
| 源块 | 每搬走一个 CW `valid_count -1`；擦除后清零 |
| L2P | 逐 CW 指向新 PBA |
| Journal | 每条搬移映射一条记录；F10 屏障后落盘 |
| Closed 列表 | victim 移除；GC 计数 +1 |
| BST 状态 | GC / 静态 WL：FREE；预测性退役：RETIRED |

**失败分支**：分配不到目标页 / 提交侧超 `FTL_SUBMIT_TIMEOUT_MS` / 等外部模块超 `FTL_WAIT_TIMEOUT_MS` ⇒ 中止，不擦 victim；
写失败 ⇒ 该 plane L2P 不动；擦除失败 ⇒ 标坏；掉电 ⇒ 每 die 后端在飞迁移 job 最多一个孤悬 COLD SB；已入 Journal 的映射由回放恢复，未入账页由 GC 回收。

<a id="s4-9" name="s4-9"></a>

### 4.9 后台调度一轮

**触发**：每轮后端服务/全局派发的**后台调度**步。

```mermaid
flowchart TD
 A["host 补发完成"] --> B{"bg_suspend"}
 B -- "是" --> Z["return"]
 B -- "否" --> C["按 pending groups 选档"]
 C --> D["ftl_sched_dispatch 后台策略步"]
 D --> E["必跑任务（强制任务）按任务表顺序"]
 E --> E1["cp_handle"]
 E --> E2["rr_handle"]
 E --> E3["mig_handle"]
 E --> E4["md_handle"]
 E --> E5["journal need_erase"]
 E --> E6["emergency CP"]
 E1 --> F["配额任务（任务表顺序 + 配额）"]
 F --> F1{"掩码允许"}
 F1 -- "否" --> G["下一任务"]
 F1 -- "是" --> F2{"配额 ≥ units"}
 F2 -- "否" --> H["截断"]
 F2 -- "是" --> F3["执行任务调用提交即返回"]
 F3 --> F4["units_left -= units"]
 F4 --> F5{"墙钟 > 4ms"}
 F5 -- "是" --> H
 F5 -- "否" --> G
 G --> F1
```

**读图要点**：负载档位与配额决定后台量；强制任务不占配额；墙钟只做兜底。

**状态变化**：这一轮的任务调用只提交/推进**一步**：GC 可能起一个 job；Journal 可能起一页写；
CP 可能推进一个 phase；RR 可能提交一条命令。真正的完成在下一轮 pump 或完成回调里。

**失败分支**：提交被背压 ⇒ 任务调用保留状态，下轮重试；强制任务卡死 ⇒ 心跳日志 +
各 job 的 stall 上限；时钟缺失 ⇒ 无准入控制（每轮跑，内部事件门防刷屏）。

---

<a id="s4-10" name="s4-10"></a>

### 4.10 大范围读写命令的拆分与物理落点

> §4.4 / §4.5 讲时序；本节用一条大请求说明：LBA 如何拆成 page/pair，page 如何落到某个 die/lun/block/page/plane/CW，以及中间的合并、标脏和读写差异。
> 本节只描述设计语义，不给代码坐标。

#### 4.10.1 示例假设

- `DIE_MAX = 2`；当前硬件 `DIE_MAX = 1`，单 die 时所有页落 die 0。
- 每页 = 2 plane × 4 CW = 8 个 512 B LBA。
- die 0 当前 HOT SB：PL0 实际块 `B0a`，PL1 实际块 `B0b`，`next_page = P0`。
- die 1 当前 HOT SB：PL0 实际块 `B1a`，PL1 实际块 `B1b`，`next_page = P1`。
- 格子内容 `LBA/顺序`：`1008/1` = LBA 1008，FTL 第 1 个下发；顺序是 die-major，不是 host LBA 顺序。
- `—` = 未使用，`Z` = 补零，`D` = dirty，`V` = valid，`X` = invalid。

#### 4.10.2 写：物理填充矩阵

`B0` / `B1` 是 super block；PL0 / PL1 的实际块号见 §4.10.3。

<table>
  <thead>
    <tr>
      <th rowspan="2">die</th>
      <th rowspan="2">lun</th>
      <th rowspan="2">SB</th>
      <th rowspan="2">page</th>
      <th colspan="4">PL0</th>
      <th colspan="4">PL1</th>
    </tr>
    <tr>
      <th>CW0</th><th>CW1</th><th>CW2</th><th>CW3</th>
      <th>CW0</th><th>CW1</th><th>CW2</th><th>CW3</th>
    </tr>
  </thead>
  <tbody>
    <tr>
      <td rowspan="2">0</td><td rowspan="2">0</td><td rowspan="2">B0</td>
      <td>P0</td>
      <td>1008/1</td><td>1009/2</td><td>1010/3</td><td>1011/4</td>
      <td>1012/5</td><td>1013/6</td><td>1014/7</td><td>1015/8</td>
    </tr>
    <tr>
      <td>P0+1</td>
      <td>1024/9</td><td>1025/10</td><td>1026/11</td><td>1027/12</td>
      <td>1028/13</td><td>1029/14</td><td>1030/15</td><td>1031/16</td>
    </tr>
    <tr>
      <td rowspan="2">1</td><td rowspan="2">0</td><td rowspan="2">B1</td>
      <td>P1</td>
      <td>1000/17</td><td>1001/18</td><td>1002/19</td><td>1003/20</td>
      <td>1004/21</td><td>1005/22</td><td>1006/23</td><td>1007/24</td>
    </tr>
    <tr>
      <td>P1+1</td>
      <td>1016/25</td><td>1017/26</td><td>1018/27</td><td>1019/28</td>
      <td>1020/29</td><td>1021/30</td><td>1022/31</td><td>1023/32</td>
    </tr>
  </tbody>
</table>

**读图要点**：

- 顺序号是 **FTL die-major 下发顺序**：die 0 先 1–16，die 1 后 17–32；
- host LBA 顺序是 1000 → 1031，和格子里的顺序号不是一回事；
- 每个 die 的 `next_page` 独立前进：die 0 从 `P0` → `P0+2`，die 1 从 `P1` → `P1+2`。

#### 4.10.3 SB 与 plane 实际块

| die | lun | SB | PL0 实际块 | PL1 实际块 | 初始 next_page |
|---:|---:|---|---|---|---|
| 0 | 0 | `B0` | `B0a` | `B0b` | `P0` |
| 1 | 0 | `B1` | `B1a` | `B1b` | `P1` |

- `page` 来自该 die 的 HOT SB `next_page`，不由 LBA 推导；
- 每个 plane 独立选块，所以 PL0/PL1 的块号可以不同；
- 同一 SB 内 `next_page` 单调递增；写满 `PAGES_PER_BLOCK` 后关闭旧 SB、开新 SB。

#### 4.10.4 拆分与读写差异

| 操作 | host LBA | page | die | lun | SB | plane | CW | 说明 |
|---|---|---|---|---|---|---|---|---|
| 写 | 1000–1007 | 125 | 1 | 0 | `B1` | PL0 + PL1 | CW0–3 | 一条 pair 写 |
| 写 | 1008–1015 | 126 | 0 | 0 | `B0` | PL0 + PL1 | CW0–3 | 一条 pair 写 |
| 写 | 1016–1023 | 127 | 1 | 0 | `B1` | PL0 + PL1 | CW0–3 | 一条 pair 写 |
| 写 | 1024–1031 | 128 | 0 | 0 | `B0` | PL0 + PL1 | CW0–3 | 一条 pair 写 |
| 读 | 1000–1007 | 125 | 1 | 0 | `B1` | L2P PBA 决定 | PBA 决定 | 不按 page 条带反推 |
| 读 | 1008–1015 | 126 | 0 | 0 | `B0` | L2P PBA 决定 | PBA 决定 | L2P miss 先加载 region |

- 32 个 LBA 先拆成 4 个 page 窗口，每页再拆成 PL0 / PL1 两段 CW；
- 写路径先进入 wbuf，页满 / 窗口切换才 flush；
- 读路径按 L2P 的 `(plane, page)` 分组，不按 host LBA 顺序。

#### 4.10.5 整合与标脏

**整合**：多个组可以拼成同一个物理页。

| 组 | host LBA | die | lun | SB | page | plane | CW |
|---|---|---|---|---|---|---|---|
| A | 1000–1003 | 1 | 0 | `B1` | `P1` | PL0 | CW0–3 |
| B | 1004–1007 | 1 | 0 | `B1` | `P1` | PL1 | CW0–3 |

- `owners = A | B`；
- 一次 NAND 写；
- 页完成后 A、B 的 `outstanding` 各减一；
- 如果 page0 只填了一半，缺失 CW/plane 补 `Z`，命令按 full pair 写，映射只确认原 CW 位图。

**标脏与确认**：

| 阶段 | die | lun | SB | page | 新页 | L2P | Journal | BST | 旧页 |
|---|---:|---:|---|---|---|---|---|---|---|
| wbuf append | 1 | 0 | `B1` | `P1` | 缓冲 | 旧 PBA | 无 | 不变 | 有效 |
| NAND program | 1 | 0 | `B1` | `P1` | 写入中 | 旧 PBA | 未确认 | 不变 | 有效 |
| confirm | 1 | 0 | `B1` | `P1` | `V` | 新 PBA；cache line `D`→clean | 追加 | valid++ | `X`，等 GC |
| program 失败 | 1 | 0 | `B1` | `P1` | 失败 | 保持旧 PBA | 不追加 | 不变 | 有效 |

- **D（dirty）**：L2P cache line 已改、尚未落盘；
- **V（valid）**：新页可读，L2P 已确认；
- **X（invalid）**：旧页不再被 L2P 指向，等待 GC。

#### 4.10.6 读：L2P PBA 决定位置

| LBA | die | lun | SB | page | plane | CW | 来源 |
|---:|---:|---:|---|---:|---:|---:|---|
| 1000 | 1 | 0 | `B1` | `P1` | 0 | 0 | L2P PBA |
| 1001 | 1 | 0 | `B1` | `P1` | 0 | 1 | L2P PBA |
| 1002 | 1 | 0 | `B1` | `P1` | 0 | 2 | L2P PBA |
| 1003 | 1 | 0 | `B1` | `P1` | 0 | 3 | L2P PBA |
| 1004 | 1 | 0 | `B1` | `P1` | 1 | 0 | L2P PBA |
| 1005 | 1 | 0 | `B1` | `P1` | 1 | 1 | L2P PBA |
| 1006 | 1 | 0 | `B1` | `P1` | 1 | 2 | L2P PBA |
| 1007 | 1 | 0 | `B1` | `P1` | 1 | 3 | L2P PBA |

读路径的三种例外：

- **L2P miss**：加载 region，本轮停下，下轮重试；
- **wbuf 命中**：该 LBA 还没编程，直接从写缓冲取；
- **未映射**：同步零填，不占 `outstanding`。

**home die 与 data die**：

- home die 管 L2P region / journal / checkpoint；
- data die 是 PBA 所在、真正执行 NAND 读写的 die；
- 两者可以不同：读可能先到 home die 查 L2P，再去 data die 读数据。

#### 4.10.7 物理地址字段

```mermaid
packet-beta
  title PBA
  0-1: "cw"
  2: "plane"
  3-6: "die"
  7-12: "page"
  13-23: "block"
```

字段来源：

- `cw` / `plane`：LBA 低 3 位；
- `die`：写路径按 `page % DIE_MAX` 选择；读路径取 L2P PBA；
- `page`：该 die 的 HOT SB `next_page`；
- `block`：该 die 的 HOT SB `plane_blocks[plane]`。

#### 4.10.8 单页填充图

```mermaid
block-beta
  columns 8
  c0["PL0 CW0<br/>1000/17"]
  c1["PL0 CW1<br/>1001/18"]
  c2["PL0 CW2<br/>1002/19"]
  c3["PL0 CW3<br/>1003/20"]
  c4["PL1 CW0<br/>1004/21"]
  c5["PL1 CW1<br/>1005/22"]
  c6["PL1 CW2<br/>1006/23"]
  c7["PL1 CW3<br/>1007/24"]
```

`block-beta` 只适合画“一页 8 个 CW”的局部；完整 block/page 矩阵用 §4.10.2 的表。

#### 4.10.9 约束清单

- **页内位置**：`cw = LBA & 3`，`plane = (LBA >> 2) & 1`。
- **page 条带**：写 `data_die = page % DIE_MAX`；读由 L2P PBA 决定。
- **block/page 来源**：该 die 的 HOT SB `plane_blocks[plane]` + `next_page`，不由 LBA 推导。
- **pair 窗口**：8 LBA 一页；写按 full pair 位图提交。
- **换块**：SB 满 `PAGES_PER_BLOCK` 页 / 含坏块 → 关旧 SB、开新 SB；每 plane 独立选块。
- **page0 屏障**：page > 0 必须等同 plane page0 成功。
- **资源**：pending 槽、FC 命令/描述符/buffer、SQ；失败回退页对，不能漏账。
- **顺序**：先编程后映射（program-before-map）；成功后 L2P + journal + BST；旧页 `X`，等 GC。
- **读**：L2P PBA 唯一真值；home die 管 L2P/journal，data die 执行 NAND 读写。

---

<a id="s5" name="s5"></a>

## 5. 数据与状态模型

> 支撑摘要：P1~P6 的数据与状态模型。

<a id="s5-1" name="s5-1"></a>

### 5.1 结构体关系

```mermaid
classDiagram
    class ftl_ctx_s {
        dev
        die
        topo
        cache
        wbuf
        table_refs
        alloc
        journal
        metadata_dir
        cp_handle
        mig_handle
        rr_handle
        sched
        flush
        trim
    }
    class ftl_dev_s {
        pending
        flags
        stats
        cache_stream
        l2p_flush_due
        cp_barrier / cp_epoch_*
    }
    class l2p_cache_s
    class pend_ctx_s
    class wb_handle_s
    class l2p_jrn_s
    class md_dir_cache_s
    class cp_handle_s
    class mig_handle_s
    class rr_handle_s
    class ftl_sched_s
    class alc_s
    class completion_table
    class instance_route_table
    class l2p_cache_line_s

    ftl_ctx_s --> ftl_dev_s : dev（设备唯一）
    ftl_dev_s *-- pend_ctx_s : pending
    ftl_ctx_s --> l2p_cache_s : cache（每 die 一份 owner）
    ftl_ctx_s --> wb_handle_s : wbuf
    ftl_ctx_s *-- alc_s : alloc
    ftl_ctx_s --> l2p_jrn_s : journal
    ftl_ctx_s --> md_dir_cache_s : metadata_dir
    ftl_ctx_s --> cp_handle_s : cp_handle
    ftl_ctx_s --> mig_handle_s : mig_handle
    ftl_ctx_s *-- rr_handle_s : read_recovery
    ftl_ctx_s --> ftl_sched_s : sched（设备一份）
    l2p_cache_s *-- l2p_cache_line_s : lines
    completion_table --> l2p_cache_line_s : ctx
    instance_route_table --> ftl_ctx_s : die → 后端
```

**读图要点**：设备级共享与每 die 后端句柄分开；完成表 ctx 生命周期覆盖在飞命令。

**所有权**：

- `ftl_ctx_s` 是**每 die 后端描述符**：持有设备级状态指针（`dev`）、L2P 缓存、模块句柄与热状态，不内嵌大表。
- 设备级共享状态只有一份（`ftl_dev_s`：pending / flags / stats / cache_stream / `l2p_flush_due` / CP barrier 与 epoch）；调度器也是设备一份（`ftl_sched_s` 实例），ctx 只持指针。
- 每个模块**自持执行状态与 workspace**，由模块提供 workspace 引用；`main` 只做装配，不决定对象落点。对象落点由平台决定，不是 FTL 契约。
- 每 die L2P 缓存的生命周期覆盖全程；cache line 会进完成表，不能是栈对象。
- 完成表的 `ctx` 可以是 `NULL`（host IO）、cache line、job、pending 槽；生命周期必须覆盖命令在飞期。
- **模块执行状态 vs 设备级数据面**：模块只拥有执行状态（FSM / 单飞行 / 计时器 / 进度计数）；设备账本与归属 die 视图分别经 `ftl_dev_s` 与归属 die API 访问。主流程通过 typed 模块入口推进，**不读/写** 模块内部的 phase / waiting / active；跨模块字段走归属 die API 或只读后端字段。
- 模块契约的公共状态类型（IDLE / RUNNING / WAITING / BLOCKED / FAILED）只描述“本轮调用之后的状态”，不是内部 phase 编号。

<a id="s5-1-1" name="s5-1-1"></a>

### 5.1.1 模块 handle 契约

公共状态类型只描述**本轮调用之后模块处于什么状态**（IDLE / RUNNING / WAITING / BLOCKED / FAILED）；模块入口只做动作（提交/推进，提交即返回），不回报内部 phase。

| 模块 | 上下文 | 入口（语义） | 查询 |
|---|---|---|---|
| BBT | allocator 的 BBT 子状态 | 推进 BBT 持久化 | — |
| Journal | journal 上下文 | 推进刷页 / 预擦 | 空闲 / 水位 / 失败查询 |
| Metadata | metadata 上下文 | 推进整理 job | 是否忙 |
| Migrate | migrate 上下文 | 推进 GC / WL / 预测 | 状态 / 计数 |
| Read recovery | read recovery 上下文 | 推进恢复 job | — |
| Checkpoint | checkpoint 上下文 | 推进 CP | —（诊断 CLI 只读） |
| L2P cache | cache 上下文 | 推进 load / flush | 行查询 / 失效原语 |
| Wbuf | wbuf 上下文 | 推进窗口 flush | 状态 / 命中查询 |

主流程只走查询接口，**不读**模块内部的 phase / waiting / active；诊断 CLI 是唯一只读例外。

**时间与超时**：模块自持单调时基；提交背压 10 ms，等外部模块 50 ms，confirm park 100 ms。cache 序列打开时的准入控制等待不计时（写序列由 Journal 配额/命令尾收尾，读序列由 128 pair 单段上限收尾，等待必然在段边界结束）；否则长顺序写会被 GC/WL 的 deadline 反复中止。时钟缺失时 deadline 不生效；平台必须提供单调时基。

<a id="s5-1-2" name="s5-1-2"></a>

### 5.1.2 字段所有权与单写者

模块契约的核心不是“接口签名”，而是**谁唯一写**。共享数据面账本保持 device 级共享；模块句柄只拥有执行状态。

| 字段 / 资源 | 归属（唯一写者） | 读者 / 接口 |
|---|---|---|
| L2P cache / region 映射 | L2P cache 模块 | 读/就绪/写查询、归属回调 |
| BST / allocator / 池 | allocator / BST 模块 | 分配/归还/块状态查询 |
| journal 持久性状态 | journal 模块 | 追加/查询 |
| metadata directory | metadata 模块 | 目录查询/整理状态 |
| pending / groups | pending 模块 | 组/子操作查询 |
| 完成派发面 | completion 模块 | 提交/排空/归属查询 |
| 各 job FSM | 各模块 | 查询接口 |
| 调度定时器 | 各模块 | 内部时基 + 查询 |
| 观测计数 | 各模块 | 查询/日志 |

**workspace 访问契约**：

| workspace | 归属 | 访问模式 | 可见性 | 生命周期/初始化 |
|---|---|---|---|---|
| 块表（blocks/closed） | allocator | 冷、大表，选块/GC 时访问 | CPU-only | 全运行期；不清零段须显式初始化 |
| free/op/spare 池 | allocator | 热，分配/归还路径 | CPU-only | 全运行期 |
| L2P cache | L2P cache | 每 I/O | CPU-only | 全运行期；每 die 一份 L2P 缓存 |
| wbuf | wbuf | 每写 I/O | CPU-only | 全运行期；被 pending 引用 |
| journal | journal | 写确认/回放 | CPU-only | 全运行期 |
| metadata directory | metadata | 读/写路径 | CPU-only | 全运行期 |
| cp/migrate/rr | 各自模块 | 后台 | CPU-only | 全运行期 |
| scheduler items | scheduler | 每 I/O | CPU-only | 全运行期；设备一份池，前 `FTL_DIE_MAX × FTL_BG_JOB_NUM` 槽按 die 预留 |

规则：

1. 每个共享字段只有一个写者；其他模块只读，写必须走归属 die API。
2. `ftl_ctx_s` 是设备描述符；模块自持 workspace；落点由平台决定。
3. 主流程只读 status/查询，不读 phase/waiting/active；诊断 CLI 是唯一只读例外。
4. 超时四层归属：NAND/FC 操作超时在引擎；FTL 模块等待用自持 deadline；周期触发用 last_run/next_ms；系统 liveness 统一由平台看门狗承担。
5. 契约的落地状态与未闭合项见 known_open_items（本文件只写契约，不写风险编号）。

<a id="s5-2" name="s5-2"></a>

### 5.2 状态机总表

| 状态机 | 状态 | 转移条件 | 谁推进 |
|---|---|---|---|
| **完成组** | `used=0 → used=1 → 完成 → used=0` | `next==total && outstanding==0` | `pend_group_*` |
| **pending 项** | READ / WRITE / READ_CACHE / WRITE_CACHE / WRITE_PAGE0 → READ_RECOVERY / WRITE_CONFIRM → 释放 | 读失败 / 写成功但 L2P 未就绪 / cache 页待结论 | `rr_handle` / `ftl_confirm_service` |
| **L2P 行** | INVALID → LOADING → CLEAN → DIRTY → FLUSHING → CLEAN/INVALID | miss / 写 / flush / 驱逐 | `l2p_cache_*` / `ftl_l2p_op_callback` |
| **Journal job** | IDLE → WRITE → （ERASE）→ IDLE | 页满 / 换块 | `jrn_handle` / `ftl_journal_op_callback` |
| **CP job** | IDLE → FLUSH_REGIONS → DIR_CKPT_* → HDR_* → TRUNC_* → DONE | phase 完成 | `cp_handle` / `ftl_checkpoint_op_callback` |
| **md job** | IDLE → RECLAIM → IDLE；IDLE → CP_READ ⇄ CP_WRITE → DIR_CKPT_* → CP_RECLAIM → DONE | 回收目标 / 压缩请求 | `md_handle` / `ftl_metadata_op_callback` |
| **块** | NONE / FREE / OPEN / CLOSED / LOG / RETIRED / BAD | 分配 / 写满 / 搬移 / 标坏 | allocator / migrate / bbt |
| **mig job** | IDLE → READ → READ_SETTLE → WRITE → WRITE_SETTLE → （WRITE_BATCH → WRITE_SETTLE_BATCH）→ FLUSH_JRN → ERASE → DONE | 页/plane 推进；批处理走 batch 分支 | `mig_handle` / `ftl_migrate_op_callback` |
| **RR job** | IDLE → PLANE → READ → PLANE_END → FINISH | 读结果 / 重试耗尽 / 提交卡死 | `rr_handle` / `ftl_read_recovery_op_callback` |
| **后台负载档位** | IDLE / NORMAL / BUSY | `pending + groups` | `ftl_sched_bg_level_select` |

**状态机的统一约定**：

- “阶段”只表示**当前该做/正在等的那一步**；是否有一条命令在飞，用独立的 `waiting` 判断
 ——提交可能因背压失败（阶段不变但无命令）。
- 纯计算阶段只从任务调用/step 进入，跑完立刻转下一个；提交阶段提交命令后原地停留，
 等完成服务函数改写。
- 完成服务函数**不**推进状态机（避免嵌套泵），推进留给下一轮任务调用。
- 所有单飞行 job 都有绝对 ms 提交 deadline（`FTL_SUBMIT_TIMEOUT_MS`），只兜“提交不出去”，不强拆在飞命令。

<a id="s5-3" name="s5-3"></a>

### 5.3 持久化对象与恢复来源

| 持久对象 | 谁写 | 谁读 | 丢失/损坏后果 |
| --- | --- | --- | --- |
| 用户数据页 | wbuf 编程 / migrate | host 读 / GC | 数据丢失 |
| 页内 META | FC（`cmd->meta`） | GC / full metadata rebuild / RR | 无法判有效 CW |
| L2P region 页 | L2P flush | L2P load | 映射回退一版 |
| Directory entry（SRAM，非持久） | `md_commit_region` / `md_load` | `md_entry_find` | 位置丢失 |
| 目录检查点记录 | CP / md job | boot | Directory 回退到旧快照 |
| Journal 页 | Journal job | boot replay | 增量丢失 |
| Checkpoint Header | CP | boot | 水位/块元数据丢失 |
| 块元数据快照 | CP | boot | 块元数据回退 |
| BBT record | BBT job | boot | 坏块表回退 |
| CP 磨损快照 | CP job | boot | 计数回退（软状态） |
| 介质版本 | CP Header / 目录检查点页 | boot | 误读旧格式 |

**恢复顺序**（不可换）：

```text
介质版本检查 → 块元数据快照 → Journal 回放 → F4 预载 → probe + pfr_boot_carve_pools
```

<a id="s5-4" name="s5-4"></a>

### 5.4 单 FTL 与全局坐标

| 概念 | 用途 |
| --- | --- |
| `FTL_DIE_MAX` / `DIE_MAX` | 静态上限 / 实际 die 数 |
| 全局 LBA | 数据通路唯一坐标 |
| 全局 region | cache 行键、脏位图键 |
| 局部 region | 映射页在归属 die 的落盘位置 |
| 归属 | L2P region 的 Journal / CP 归属 |
| die 后端 | allocator / wbuf / Journal / CP / GC 执行上下文 |
| L2P 缓存 | 每个 die 一份 L2P cache；region 的 load / flush 只经其归属 die |

不变量：

1. **数据通路一律全局 LBA**；只有“映射页落盘位置”用局部 region，转换只有一个漏斗。
2. **cache 行/脏位图用全局 region**；load/flush/commit 解析归属 die 后，用归属 die 的 metadata / Journal 视图；data die 由 PBA 携带。
3. **L2P cache 按 die 各一份**（L2P 缓存数组），由设备级 `l2p_device_init` 在 boot 时逐 die 初始化一次；任何 region 访问都先解析归属 die，只操作归属 die 的那一份。
4. **介质版本**：单 die = BASE；多 die = bit31 | topology 哈希。拓扑变化 ⇒ 版本不符 ⇒ 首启格式化一次。

**多 LUN 设计边界**：写策略按 page 条带选择首选 data die；data die 以 L2P PBA 为真值；每个 die 有独立的 L2P 缓存与执行后端。跨 LUN superblock 条带、跨 LUN GC/WL 不在当前范围；未实机验证的部分见验证入口。

<a id="s5-5" name="s5-5"></a>

### 5.5 不变量清单

| 模块 | 不变量 | 谁维护 | 违反后果 |
|---|---|---|---|
| Allocator | 四类池各有唯一闸门 | `allocator_*` | 容量无声流失 |
| Allocator | `state == FREE` ⟺ 在 Free Pool | 入池/出池闸门 | 重复分配/漏账 |
| Allocator | BAD 永不进池 | `alc_free_push` | 坏块被当空闲块 |
| Allocator | Closed 列表 swap-remove，指针不跨调用 | `allocator_*_closed_*` | 悬空指针指向别的条目 |
| Allocator | 退役先出池再 RETIRED | `migrate.c` | 退役块被再次分配 |
| BST | `valid_count` = CW 级真值 | 写/搬移/TRIM/擦除 | GC 选错 victim |
| BST | `state` 与 `temp` 正交 | setter | 温度被状态转移清掉 |
| L2P | 同一 region 只有一行 | `l2p_line_find` | 两行分叉、映射不一致 |
| L2P | FLUSHING 可读不可写；LOADING 不可读写 | 三态检查 | 落盘旧快照/RAM 新值分叉 |
| L2P | 写路径先 ready 再 write | `ftl_confirm_write` | 静默丢更新 |
| Journal | 回放判据是整页 `page_seq+entry_count` | Journal 回放 | 跨水位条目丢失 |
| Journal | 同 LBA 合并受 `merge_floor` 约束 | `jrn_append` | 块元数据增量漏记 |
| Journal | 同一块每圈只擦一次 | `pre_erased_block` | 双倍磨损 |
| CP | 快照点在 job 起点 | `cp_job_begin` | 两边都不认，丢映射 |
| CP | flush → 目录检查点 → 块元数据 → 磨损 → Header → 截断 | `cp_job_step` | boot 预载未落盘 region |
| Metadata | md_slot_pair_append 只取槽；commit 才登记 | `l2p_cache` | Directory 指向未写页 |
| Metadata | 目录检查点先于 victim 擦除 | metadata job phase | 掉电后映射永久丢失 |
| Metadata | 固定层永不写 | `md_slot_pair_append` | 反向映射到擦除态页 |
| Migrate | 写新页 → 改 L2P/Journal → F10 → 擦旧块 | `mig_job_step` phase | 掉电丢数据 |
| Migrate | 分配不到目标页 ⇒ 不擦 victim | 迁移中止 | 擦掉未搬的有效页 |
| RR | 托管项不递减组 outstanding | `rr_handle` / `ftl_host_io_op_callback` | 组提前完成/丢通知 |
| wbuf | 归属位图逐组记录，完成逐组递减 | wbuf 编程 / pending | 组完成计数错乱 |
| Service | pump 每轮一次；每 die 后端都 service | `ftl_service`（`main` 编排） | NAND 配额重复/实例饿死 |

---

<a id="s6" name="s6"></a>

## 6. 已知限制与待办

> 支撑摘要：摘要承诺之外的未实现 / 未验证项。

> 这是全文**唯一的待办出口**。各模块正文只描述当前设计，未实现/未验证项统一列在这里。

<a id="s6-1" name="s6-1"></a>

### 6.1 未验证状态

当前未实现 / 未验证项与残余风险见 `docs/design/known_open_items.md`；测试方法、上板结果与吞吐快照见 `docs/guides/testing_guide.md`。

<a id="s6-2" name="s6-2"></a>

### 6.2 已知限制

**恢复与元数据**

| 限制 | 影响 | 触发条件/备注 |
|---|---|---|
| 同页双 plane 合并回写未实现 | region 写回逐条追加，单 plane 编程 | 当前设计不追求配对；配对会与“尽快落盘”冲突 |
| Checkpoint 批量写未实现 | 每个 region 各写一页，元数据 GC 开销未摊薄 | 与元数据写模型相关，非当前优先级 |
| 无 shutdown journal flush | 干净启动也要 probe 池块 | “末页丢失”与干净关机在介质上不可区分 |
| full metadata rebuild 明显慢于快照路径 | 快照损坏时恢复较慢 | 耗时与测试条件见验证文档；rebuild 是兜底 |
| 日志区固定 96 块（12 MiB） | 碎片会让 live 块逼近上限、压缩腾挪空间有限 | 容量已扣；压缩按活块水位（>64）触发，一次退多个稀疏 victim |
| 目录检查点/元数据池磨损集中 | 目录检查点磨损高于数据块 | 本仓磨损不是约束；池大小是为启动/形态而非磨损优化 |
| 介质版本不符即全片格式化 | 升级会擦掉旧数据 | 判据是“老固件介质在新固件下会否被误读”；这是有意的安全兜底 |

**数据面与性能**

| 限制 | 影响 | 备注 |
|---|---|---|
| CLOCK-pro / 自适应预取未实现 | 热点命中率有提升空间 | 顺序读单 region 预取已实现；自适应/多 region 预取未做；见 §3.5 |
| 读路径不查 Journal overlay | thrashing 下多一次 region load | 独立改造，未纳入当前范围 |
| GC Bitmap（Layer 2）未实现 | 掉电后 GC 从头重搬 | 用“擦除前 flush Journal”闭合等价窗口 |
| Cache Program 仅限 host 16 KiB / GC 全 pair 批次 | 小请求、静态 WL、跨块边界仍走普通 multi-plane | 15h 中间页不确认；失败关闭目的 SB；掉电注入未做（见 `known_open_items`） |
| N=4 未就绪 | 片上 SRAM 装不下 4 实例 | 需要表瘦身或外置 DRAM；N=2 已能链接 |
| 无外置大缓冲 | DRAM-less：L2P 与元数据常驻片上 SRAM | 设计选择；不依赖外置 DRAM |
| 无 NVMe host / RTOS | host 入口是 USB MSC（BOT）与 UART CLI | 有意不实现 NVMe；学习主控的同步等待足够 |

**读恢复**

| 限制 | 影响 | 备注 |
|---|---|---|
| `0x89` 读重试在本器件是保留地址 | read-retry 的 SET_FEATURES 路径空转 | **用户明确不处理**；恢复实际依赖邻居页/ECC/标坏搬移 |
| Stage 3（XOR/RAID）未实现 | 单页不可纠错时只能标坏/丢数据 | 与 ADR-3 一致 |
| 预测巡检只扫 Closed 块 | Open 块劣化要等关闭后才搬 | 在写块不搬，避免与写指针冲突 |

**接口与测试**

| 限制 | 影响 | 备注 |
|---|---|---|
| FTL 模块内部 API 仍演进 | host/boot 入口为 `ftl_interface.h`（API v1）；模块内部签名/枚举/访问器仍可能变 | `ftl_interface.h` 是 host/boot 契约；CLI 诊断仍是内部例外；用户后续可能换模块 API |
| UT 测试源由用户维护 | 覆盖率以用户维护的测试集为准 | 不为 UT 回退生产代码；板端结果见 §6.1 的验证文档 |
| 每 die L2P 缓存的跨 LUN 公平性未实测 | 某归属可能占满 flush credit | 当前 `inflight.flush` 是每 cache 的 credit 池；后续按实测调 |

<a id="s6-3" name="s6-3"></a>

### 6.3 后续阶段

| 阶段 | 内容 | 出口判据 |
|---|---|---|
| **单 die 上板回归** | 启动三分支、读写、flush、map、CP、断电重启、GC | 串口日志 + CLI 结果；覆盖 fresh/clean/PF |
| **阶段 D 审计** | 文档/代码一致性、不变量与负例、未验证分支清单 | 每条不变量有“能失败的输入”；文档引用可解析 |
| **多 LUN 实机** | 多 die/多 LUN 的并发、每 die L2P 缓存、归属过滤 | 有对应硬件后再做；当前只有单 die 实机 + 双实例链接证明 |
| **API 定稿** | 按新接口重构调用点与文档 | 用户发话后再动 |
| **性能/容量优化** | CLOCK 升级、GC bitmap、CP 批量写、N=4 表瘦身 | 有实测瓶颈后再排优先级 |

<a id="s6-4" name="s6-4"></a>

### 6.4 明确不实现

| 项 | 原因 |
|---|---|
| RAID / XOR 恢复 | `CONFIG_FC_RAID` 保持 0；SLC 单盘优先级低（ADR-3） |
| SLC Cache | 介质本身是 SLC（ADR-10） |
| Cache Program 的提前确认 / write-back (写回) | 15h 不确认映射；见 ADR-15 的受限批次 |
| NVMe host / 门铃（doorbell）流控 | 学习主控不实现 NVMe；host 为 USB MSC / UART CLI（ADR-14） |
| RTOS | 单线程 superloop + ISR 足够；主控常见形态 |
| SDRAM 参与 FTL | DRAM-less 设计不依赖外置 DRAM |
| `0x89` 读重试修正 | 本器件保留地址；用户明确不处理 |

---

<a id="s7" name="s7"></a>

## 7. 附录

> 支撑摘要：P1~P6 的常量、结构与判据索引。

<a id="s7-a" name="s7-a"></a>

### 7.A 常量/阈值总表

> 值为设计参数；具体定义在对应模块头文件。这里只给名称、值/推导与设计含义，不列文件路径。
> 改阈值前先读对应模块的“背景与需求”，确认它解决的是什么问题。

#### 几何与地址

| 常量 | 值 / 推导 | 说明 |
|---|---|---|
| `PAGE_MAIN_SIZE` | 2048 B | 页主区 |
| `CW_SIZE` | 528 B | `[META:4][CRC:4][USER:512][PARITY:8]` |
| `CW_NUM` | 4 | 每页 CW 数 = 映射单元数 |
| `PAGES_PER_BLOCK` | 64 | 每块页数 |
| `BLOCKS_PER_PLANE` | 2048 | 每 plane 块数 |
| `PLANE_NUM` | 2 | 每 die plane 数 |
| `FTL_BLOCK_TOTAL` | `BLOCKS_PER_PLANE × PLANE_NUM` = 4096 | 每 LUN 块数 |
| `FTL_IU_BYTES` | 512 B | 映射单元 = CW 用户区 |
| `FTL_IU_TOTAL` | `L2P_REGIONS_PER_INSTANCE × 512 × DIE_MAX` | 映射寻址空间，非主机容量 |
| `FTL_DIE_MAX` / `DIE_MAX` | `CH_NUM × CE_NUM × LUN_NUM` / 运行时扫描结果 | 静态上限 / 实际 die 数 |
| `L2P_REGION_SHIFT` | 9（512 entry/region） | |
| `FTL_LBA_PER_PAIR` | 8（2 plane × 4 CW） | |
| PBA 位序 | CW(0) / PLANE(2) / DIE(3) / PAGE(7) / BLOCK(13) | |
| PAA 位序 | CW(0) / PAGE(2) / PLANE(8) / BLOCK(9) / LUN | |

#### L2P cache

| 常量 | 值 | 说明 |
|---|---|---|
| `L2P_CACHE_SIZE` | 64 | cache 行数 |
| `L2P_FLUSH_MAX_INFLIGHT` | 4 | 写回在飞上限 |
| `L2P_SYNC_GUARD_MAX` | 100,000 | 同步自旋预算 |
| `L2P_THRASH_WINDOW` | 256 | 抖动检测窗口 |
| `L2P_THRASH_ENTER_PCT` / `L2P_THRASH_EXIT_PCT` | 90 / 70 | 进入/退出门限 |
| `L2P_ENTRIES_PER_REGION` | 512 | 每 region 条目数 |
| L2P 表大小 | `FTL_CW_TOTAL × 4 B` = 4 MiB | 每 die 后端全表派生量 |

#### Host / pending

| 常量 | 值 | 说明 |
|---|---|---|
| `FTL_PENDING_MAX` | 32 | 待下发子操作上限 |
| `FTL_GROUP_MAX` | 32 | 完成组上限 |
| `FTL_PENDING_CMD_NONE` | `0xFFFF` | 脱钩态哨兵 |
| `FTL_DRAIN_STALL_MAX` | 8 | 组 drain 连续无进展上限 |
| `FTL_LBA_MAX` | `FTL_HOST_DATA_BLOCKS_PER_INSTANCE × PAGES_PER_BLOCK × CW_NUM × DIE_MAX`（= 868,352） | 映射空间 LBA 上限 |
| `FTL_OP_REQ_TABLE_SIZE` | `FC_COMMAND_POOL_DEPTH`（= 64） | 按 command_id 直接索引；容量 = 池深 |
| `FTL_SUBMIT_TIMEOUT_MS` / `FTL_WAIT_TIMEOUT_MS` / `FTL_GROUP_DRAIN_TIMEOUT_MS` | 10 / 50 / 100 ms | 提交 / 等外部模块 / confirm park |

#### Journal

| 常量 | 值 | 说明 |
|---|---|---|
| `JOURNAL_BLOCKS` | `CW_NUM` = 4 | 环形池块数 |
| `JRN_PAGE_SIZE` | 2048 B | 页大小 |
| `JRN_HEADER_SIZE` | 16 B | 页头 |
| `JRN_ENTRIES_PER_PAGE` | 127 | 通用页条目数 |
| `JRN_SEG_ENTRIES_PER_PAGE` | 508 | 顺序流映射页条目数 |
| `JRN_FULL_THRESHOLD` / `JRN_CRITICAL` | 85% / 95% | 水位 |
| `JRN_MAGIC` / `JRN_MAGIC_SEG` | `0x524F554A` / `0x4745534A` | 页头 magic |
| `JRN_BLOCK_NONE` | `0xFF` | 无块哨兵 |

#### Checkpoint

| 常量 | 值 | 说明 |
|---|---|---|
| `CHECKPOINT_POOL_BLOCKS` | 8 | CP 池块数 |
| `FTL_CHECKPOINT_BLOCK_WORD_BYTES` | 2 | 块元数据 word 字节数 |
| `FTL_CHECKPOINT_BLOCK_WORDS_PER_PAGE` | 1024 | 每页 word 数 |
| `FTL_CHECKPOINT_BLOCK_PAGES` | 4 | 块元数据快照页数 |
| `FTL_CHECKPOINT_RECORD_PAGES` | 21 | 每 record 页数 |
| `FTL_CHECKPOINT_WEAR_ENTRY_BYTES` | 8 | 磨损条目字节数 |
| `FTL_CHECKPOINT_WEAR_ENTRIES_PER_PAGE` | 256 | 每页磨损条目数 |
| `FTL_CHECKPOINT_WEAR_PAGES` | 16 | 磨损快照页数 |
| `CP_MAGIC` | `0xCCCCCCCC` | Header magic |
| `CP_WRITE_INTERVAL` | 1024 | 写入量触发 |
| `CP_TIME_INTERVAL_MS` | 10,000 ms | 定时触发 |
| `CP_T3_MIN_JOURNAL_DELTA` | 64 | Journal 增量触发 |
| 块元数据 word 位域 | valid 10 / state 3 / temp 1 / pool 2 | |

#### Metadata

| 常量 | 值 | 说明 |
|---|---|---|
| `DIR_CKPT_POOL_BLOCKS` | 32 | 目录检查点池块数 |
| `DIR_CKPT_ENTRIES_PER_PAGE` | 256 | 每页条目数 |
| `DIR_CKPT_PAGE_COUNT` | 16（主 8 + 备 8） | 每次记录页数 |
| `DIR_CKPT_RECORDS_PER_BLOCK` | 4 | 每块记录数 |
| `BBT_POOL_BLOCKS` | 2 | BBT 池块数 |
| `METADATA_DIR_ENTRIES` | 2048 | Directory 条目数 |
| `md_entry_s` | 7 B | Directory 条目 |
| `md_dir_ckpt_page_s` | 2048 B | 目录检查点页 |
| `FTL_MEDIA_LAYOUT_VERSION` | 17（单 die）/ `0x80000000 \| topology hash`（多 die） | 介质格式版本（v17：CP barrier_wal） |
| 目录检查点触发 | dirty 置位（元数据 job 异步） | |

#### Allocator / BST

| 常量 | 值 | 说明 |
|---|---|---|
| `FREE_POOL_TARGET` | 32 | 目标水位 |
| `FREE_POOL_EMERGENCY` | 8 | 紧急水位 |
| `FTL_OP_PERCENT` | 10%（204 块/plane） | OP 预留 |
| `FTL_SPARE_POOL_PER_PLANE` | 50 | Spare 池 |
| `SUPER_BLOCK_LIST_MAX` | `FTL_BLOCK_TOTAL` = 4096 | Closed 列表上限 |
| `bst_block_s` | 20 B | BST 条目 |
| 块状态 | NONE / FREE / OPEN / CLOSED / LOG / RETIRED / BAD | |
| 温度 | HOT=0 / COLD=1 | |

#### GC / WL / 迁移

| 常量 | 值 | 说明 |
|---|---|---|
| `GC_WEIGHT_VALID` / `GC_WEIGHT_ERASE` / `GC_WEIGHT_TEMP` / `GC_WEIGHT_AGE` | 500 / 200 / 200 / 100 | victim 评分权重 |
| `GC_TRIGGER_WATERMARK/EMERGENCY` | 0x01 / 0x08 | 触发位 |
| `WL_THRESHOLD` | 200（UBI 模型；本仓自拟） | 磨损差门限 |
| `WL_MIN_WRITES` | 1000 writes（启动门，一次性） | |
| `WL_MIN_VALID_RATIO` | 70% | |
| `WL_EVAL_INTERVAL_MS` | 5,000 ms | 求值节拍 |

#### CP 磨损快照 / BBT

| 常量 | 值 | 说明 |
|---|---|---|
| `CP_WEAR_RISING_MASK` / `CP_WEAR_HEALTH_MASK` | `0x0F` / `0x03` | ECC 趋势/健康掩码 |
| `BBT_MAGIC` | `0x424254AB` | |
| `BBT_BITMAP_SIZE` | 512 B（4096 bit） | |
| 出厂标记列 | 2048 | spare 首字节 |

#### 读恢复

| 常量 | 值 | 说明 |
|---|---|---|
| `RR_ECC_RISING_THRESHOLD` | 4 | ECC 上升阈值 |
| `RR_ECC_HIGH_WATER` / `RR_ECC_MAX` | 6 / 15 | 高水位 / 上限 |
| `RR_READ_DISTURB_THRESHOLD` | 1000 | read disturb 阈值 |

> 本器件 `0x89` 是保留地址，本仓不启用 SET_FEATURES 读重试。

#### 后台调度

| 常量 | 值 | 说明 |
|---|---|---|
| `FTL_BG_JOB_NUM` | 10 | 后台任务数 |
| `NAND_SUBMIT_BUDGET` | 4 | 每轮 fc_service 上限 |
| `L2P_FLUSH_MAX_NORMAL` / `L2P_FLUSH_MAX_BUSY` | 4 / 1 | 每轮 flush 条数 |
| `GC_EVAL_INTERVAL_MS` | 10 ms | GC 求值 |
| `GC_NOGAIN_BACKOFF_MS` | 5,000 ms | 无收益退避 |
| `RR_SCAN_INTERVAL_MS` | 1,000 ms | 预测巡检 |
| 负载档位配额 | IDLE 4 / NORMAL 4 / BUSY 1（工作量单位） | |
| `BG_ROUND_HARD_LIMIT_US` | 4,000 µs | 单轮墙钟上限 |
| `FTL_SCHED_MAX_WORK` | 128 | 每 die 工作项上限 |
| `FTL_SCHED_HOST_MAX` / `FTL_SCHED_HOST_READ_RESERVE` | 32 / 4 | host item 上限 / 读保留 |
| `FTL_SCHED_L2P_LOAD_CREDIT` / `FTL_SCHED_L2P_PREFETCH_CREDIT` | 8 / 2 | L2P load credit |
| `FTL_SCHED_L2P_FLUSH_MAX` | 64 | flush item 活动上限 |
| `FTL_FC_CP_CMD_HEADROOM` / `FTL_FC_CP_DESC_HEADROOM` / `FTL_FC_CP_BUFS_HEADROOM` | 2 / 8 / 8 | CP 资源保底 |

#### FC 资源

| 资源 | 值 | 说明 |
|---|---|---|
| 命令池 | 64 | |
| 描述符池 | 256 | |
| 缓冲池 | 128 × 528 B | |
| SQ / HSQ / CQ | 64 / 16 / 64 | |

> 内存占用与对象落点属于平台文档；本设计只约束 workspace 的所有权、访问温度与生命周期（§5.1.2）。不清零 workspace 必须由拥有它的模块显式初始化。

<a id="s7-b" name="s7-b"></a>

### 7.B 当前结构索引

> 只列类型/字段语义，不列文件路径；实现细节直接看代码。

| 结构 | 所属 | 关键字段/用途 |
|---|---|---|
| `ftl_ctx_s` | FTL 描述符 | topo / cache* / pending / wbuf* / table_refs / alloc / journal* / metadata_dir* / cp_handle* / mig_handle* / read_recovery_handle / rr_page_scratch* / sched / cache_stream / flush / trim / flags / stats |
| `ftl_storage_s` | 装配引用 | table_refs* / metadata_dir* / journal* / cp_handle* / migrate* / wbuf* / rr_page_scratch* |
| `ftl_io_req_s` | 对外请求 | lba / buffer / count / cmd_remaining / 完成通知 |
| `pend_req_s`（40 B） | pending | 归属位图 / op / n_cw / cw_bitmap / lba / new_pba / new_pba1 / cache_gen |
| `pend_group_s`（48 B） | pending | next / total / outstanding / aggre准入控制_status |
| `l2p_cache_s` / `l2p_cache_line_s` / `l2p_owner_s` | L2P cache | 行状态 / entries / clock / 脏位图；归属回调 {die, metadata_dir, alloc, topo} |
| `l2p_jrn_s` / `jrn_handle_s` | journal | 页缓冲 / 游标 / sequence / merge_floor / pre_erased_block / 失败观测 / alloc 引用 |
| `cp_header_s` / `cp_handle_s` | checkpoint | Header / 块元数据快照 / 磨损快照 / phase / 快照位图 / cp_state / `cp_state.last_cp_ms` |
| `md_entry_s` / `md_dir_ckpt_page_s` / `md_ring_s` / `md_dir_cache_s` / `md_handle_s` | metadata | Directory / 目录检查点 / 池几何 / 回收压缩 job |
| `bst_block_s` / `ftl_table_refs_s` / `alc_s` / `super_block_s` | allocator/BST | BST / 表引用 / 池计数 / SB |
| `mig_handle_s` | migrate | phase / kind / post / victim / cw_bitmap / page_buf / GC-WL-predict 节拍 / 计数 |
| `rr_handle_s` | read recovery | stage / waiting / pending_idx / page / page_lba / recovered / all_ok / retry_count |
| `wb_handle_s` | wbuf | data / occupied / 归属位图 / open / base |
| `ftl_mod_state_e` / `ftl_mod_status_s` | 模块契约 | 模块状态 / 公共 status 前缀（现仅 wbuf） |
| `ftl_sched_bg_s` / `bg_task_s` | ftl_sched | 任务表 / 配额 / 负载档位（10 项） |
| `ftl_sched_s` / `ftl_work_item_s` | ftl_sched | 工作项 / credit / 分派 / 回收 / 统计 |
| `ftl_cache_stream_s` | ftl_ctx | 顺序检测 / 预取 / 读序列 / 观察计数 |
| `bbt_header_s` / `bbt_state_s` | BBT | 坏块位图 / 池游标 / 异步持久化 handle |
| `cp_wear_entry_s` | checkpoint | CP 磨损快照条目（8 B/块） |

<a id="s7-c" name="s7-c"></a>

### 7.C 静默失效与证据判据清单

静默失效、假通过与证据判据见 [`common/fault_capture.md`](common/fault_capture.md) 的「静默失效与证据判据清单」。本节不再在 FTL 设计文档中重复代码级例子。

---

<a id="s7-d" name="s7-d"></a>

### 7.D 术语速查

统一术语表见 [`../glossary.md`](../glossary.md)。本节不再维护副本；正文首次出现按
「专业中文（English）」书写。
