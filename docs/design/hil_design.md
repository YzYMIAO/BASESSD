# HIL 设计（Host Interface Layer，主机接口层）

> 本文描述 HIL 的设计：层职责、请求表示、提交 / 完成路径、两个前端（USB MSC / UART CLI）
> 的适配与仲裁、失败语义与不变量。
>
> 本文是 **architecture design**；测试设计见 [`hil_ut_design.md`](hil_ut_design.md)，
> USB 上板验证见 [`../guides/usb_msc_verify.md`](../guides/usb_msc_verify.md)，
> 风险与缺口状态见 [`known_open_items.md`](known_open_items.md)。本文正文不承载
> 变更史、验证记录与台账编号。
>
> 行业坐标：HIL 是 [`fc_nand_design.md`](fc_nand_design.md) §6.2 分层中的
> **HIL（Host Interface Layer）**。主流 HIL 机制见
> [`storage_controller_design.md`](storage_controller_design.md) §6；当前平台与
> 主流主控的差距见 [`controller_target_features.md`](controller_target_features.md) §6。

---

<a id="s0" name="s0"></a>
## 0. 摘要与阅读路径

### 0.1 一页摘要

**问题**：主机请求有两个来源（USB MSC 与 UART CLI），而底层 FTL 是异步模型。
没有统一层时，两个前端会各自做校验、完成判断与资源回收；BOT 又没有硬件队列、
门铃与完成中断，设备侧必须用软件补足这些职责。

**方案要点**：

1. 前端把协议命令归一成一条 **host request**；
2. **host_io** 是 entry + host mutex 的唯一受理入口；**host 请求表** 提供固定 tag 表；
3. **controller** 做入口校验，把整条请求交给设备级 FTL；FTL 建一个完成组，
   组内按 die-major 下发；
4. FTL 组完成写回 `group_status`，HIL 回调转成 `completion_status` 并置完成标志；
5. FLUSH / TRIM 由 controller 每轮推进；FLUSH 覆盖全部 die 后端。

**范围**：HIL 的职责边界、请求表示、提交与完成、两个前端适配、失败语义、不变量。

**非目标**：FTL / FC 的内部策略；USB 协议栈本身；NVMe 队列（只在 §9.4 列扩展方向）。

**约定**：host 全局 LBA；1 LBA = 1 IU = 512 B；一条 host 请求 = 一个 FTL 完成组。
HIL 不再保存 LUN 路由表，也不做子请求拆分；写策略按 page 条带选 data die，data die 以 L2P PBA 为真值。

### 0.2 阅读路径

| 你想知道 | 读本文 |
|---|---|
| HIL 负责什么、不负责什么 | [§1](#s1) |
| 术语、一层总览、主循环 / 运行时状态机 | [§2](#s2) |
| 请求对象、tag、完成状态字段 | [§3](#s3) |
| READ / WRITE / FLUSH / TRIM 怎么提交；启动时容量 / 默认分区怎么定 | [§4](#s4) |
| FTL 组完成怎么变成一次 host 回执 | [§5](#s5) |
| USB 与 CLI 为什么能同时在场、谁让路给谁 | [§6](#s6) |
| 一条命令从进入到回执的完整路径 | [§7](#s7) |
| 哪些不变量不能破、破了会怎样 | [§8](#s8) |
| 和 NVMe / SATA / eMMC CMDQ 差在哪 | [§9](#s9) |
| 当前设计限制 | [§10](#s10) |

---

<a id="s1" name="s1"></a>
## 1. 背景、需求与边界

### 1.1 为什么需要 HIL

没有 HIL 时，会出现四类问题：

1. **重复逻辑**：USB 与 CLI 各自做 LBA 校验、缓冲检查与完成判断，任一处漏掉就产生
   不一致的 host 语义。
2. **拓扑泄漏**：主机只给全局 LBA，die / LUN 归属必须由 FTL 单点决定；前端不应
   持有第二张路由表。
3. **互斥缺失**：当前 FTL 的 host 组按近串行（在飞 ≤1~2）设计；调试命令与 PC IO
   互相插队会抬高空闲组数并破坏时序假设。
4. **完成语义分裂**：同步失败、异步失败、超时、撤销、迟到完成需要同一套规则；分散在
   两个前端就无法保证一致。

HIL 的存在，就是把「主机协议差异」挡在 FTL 之外，并把请求生命周期收口到一个互斥锁。

主流 HIL 还承担协议解析、队列、门铃与完成中断；本仓是 BOT 前端，没有这些硬件机制，
因此用 host 请求表与完成标志轮询替代。主流形态见
[`storage_controller_design.md`](storage_controller_design.md) §6.2。

### 1.2 在 SSD 分层中的位置

本仓的对应关系：

| 行业部件 | 本仓实现 | 说明 |
|---|---|---|
| HIL | HIL 模块 + 主循环 | 主机前端、请求表示、完成闸门（FTL 组 → host 状态） |
| FTL | FTL 模块 | L2P、GC、WL、Journal、Checkpoint、BBT |
| FC（硬件） | FC 模块 + NAND 模块 | 两者合起来才等于行业的一个硬件 FC |
| DRAM | FC 缓冲池 + FTL 片上数组 | DRAM-less：片上缓冲即页缓冲 |
| 队列 / 门铃 / 完成 | 无环形队列与门铃；host 请求表 + 完成标志轮询替代 | 见 §9 |

### 1.3 HIL 做什么、不做什么

HIL 拿到的是一条**已解析的主机请求**（地址 + 长度 + 数据缓冲 + 操作类型）。它做四件事：

1. **前端适配**：把 USB MSC（SCSI BOT）与 UART CLI 的命令归一成 host request；
2. **入口校验**：运行时 LBA 容量、长度、缓冲容量与缓冲指针、controller 状态；
3. **组提交**：把整条请求交给设备级 FTL；一条 host 请求 = 一个 FTL 完成组，
   组内 die-major 拆分由 FTL 决定；
4. **完成回执**：把 FTL 组状态经完成标志交回前端；FLUSH / TRIM 作为异步单飞行
   命令由 controller 每轮推进。

以下属于 FTL 或 FC，**不得**在 HIL 里重复实现：

- 访问哪些物理 plane / block、单 plane 还是双 plane 编程；
- L2P 查表、GC / WL / Journal / Checkpoint、坏块管理；
- ECC、加扰、NAND 命令时序、通道仲裁；
- 数据在 NAND 上的实际搬运。HIL 只持有主机缓冲指针。

判据出处：[`fc_nand_design.md`](fc_nand_design.md) §6.2.1「设备侧固件拿到的是已解析
的请求；访问哪些物理单元、数据怎么搬归固件」。

### 1.4 两个前端

| 前端 | 协议形态 | 特点 |
|---|---|---|
| USB MSC | USB BOT + SCSI READ / WRITE / SYNCHRONIZE CACHE / UNMAP / FUA | 面向 PC 文件系统；异步回调模型；允许写 lookahead |
| UART CLI | 行命令 `wr` / `rd` / `tr` / `fl` 等 | 调试前端；命令 handler 内自带 runtime pump 同步等待 |

两个前端共用同一个 controller、同一张 host 请求表和同一套完成通道；差异只在
「命令怎么进来、结果怎么回去」。

### 1.5 需求、约束与非目标

**运行环境约束**（决定了下面的设计形态）：

- 单线程主循环，没有完成中断；提交与完成都发生在主循环上下文。
- USB 侧是 BOT：CBW → data → CSW 串行，同一时刻只有一条 SCSI 命令；写路径允许
  同一条命令的两个 chunk 同时在飞（lookahead）。
- FTL 是异步模型：一次提交建一个设备级完成组；完成回调不得调用同步的 FLUSH / TRIM。
- host 输入不可信：LBA、长度、缓冲指针都在 HIL 入口校验。
- 没有 DRAM：主机缓冲指针直接交给 FTL，HIL 不做第二条数据拷贝。

**非目标（v1）**：

- USB HS / ULPI；多 LUN、CD-ROM、removable eject；
- 文件系统解析（U 盘由主机格式化）；
- NVMe SQ / CQ、doorbell、中断完成（扩展方向见 §9.4）。

平台为什么只能选这条路线，见
[`controller_target_features.md`](controller_target_features.md) §6.3。

---

<a id="s2" name="s2"></a>
## 2. 术语与总览

### 2.1 术语与定义

| 术语 | 含义 | 主流对应 / 差异 |
|---|---|---|
| host request<br/>主机请求 | 已解析的主机命令：opcode + 全局 LBA + 长度 + 缓冲 | 本仓自定：内部归一化请求；主流对应 NVMe command / SCSI CDB 解析后的执行请求 |
| FTL group<br/>FTL 完成组 | 一条 host 请求在 FTL 内的完成单元；组内由 FTL 拆子操作 | 近似 NVMe command 的完成上下文；本仓复用 pending group |
| region<br/>映射区间 | FTL 的 L2P region：512 LBA = 1 NAND 页主区 | 不是 HIL 概念；仅用于说明 FTL 内部坐标 |
| host entry<br/>请求表项 | 固定数组中的一项，保存一个 host request | 本仓自定：概念近似 NVMe SQ slot，但没有环形队列 / doorbell |
| tag | entry 的数组下标，分配时写入 | NVMe command tag（本仓固定 `SSD_HOST_ENTRY_NUM` 项） |
| owner | 该 entry 由哪个前端分配 | 本仓自定：只记录归属，不参与调度 |
| host mutex<br/>跨前端互斥锁 | 同一时刻只允许一个前端向 controller / FTL 提交 | 本仓自定：mutex-like 互斥；主流用多队列 + 硬件仲裁，但仲裁是并发选择，不是同一机制 |
| complete flag<br/>完成标志 | 前端轮询的唯一完成判据 | 简化自 NVMe CQ 完成通知；本仓是单一标志 + 主循环轮询 |
| completion status<br/>host 可见状态 | 一次请求最终对主机可见的结果 | SCSI sense / NVMe status |
| group status<br/>组状态 | FTL 组完成时写入的状态 | 近似 NVMe completion status；HIL 回调后才转 host 可见状态 |
| can_release<br/>可释放 | FTL / controller 不再引用该请求，entry 可以归还 | 本仓自定：主流是 descriptor release / quiesce |
| timeout latch<br/>超时终态 | 超时回执后不接受迟到完成改写状态 | 本仓自定：主流用 abort + 丢弃迟到完成 |
| session generation<br/>会话代次 | 每次 mount / umount 推进一次，用于判定旧会话的完成 | 本仓自定：近似 queue reset / namespace generation |
| IU<br/>映射单元 | FTL 的一个映射单位（本仓 = 512 B = 1 CW 用户区） | Indirection Unit（主流常为 4 KiB） |
| VWC<br/>易失写缓存 | 写提交即回执，失败延迟上报 | volatile write cache (易失写缓存) |

> **术语**：本仓是 **single FTL**：一份全局映射命名空间与设备级控制状态管理所有
> LUN，per-die 只保留 owner cache 与执行后端。HIL 不切子请求、不保存 LUN 路由表；
> 写策略按 page 条带选 data die，data die 以 L2P PBA 为唯一真值。

### 2.2 一层总览

```mermaid
flowchart TD
    subgraph HOST["主机侧"]
        PC["PC 文件系统"]
        CLI["UART CLI"]
    end
    PC --> USB["USB MSC 前端"]
    CLI --> CLIF["CLI 前端"]
    USB --> IO["host_io<br/>请求表 + entry/mutex"]
    CLIF --> IO
    IO --> CTL["controller<br/>校验 / 组提交 / FLUSH·TRIM"]
    CTL --> FTL["single FTL<br/>全局映射 + per-die 后端"]
    FTL --> FC["FC / NAND"]
    FTL -. "group_status" .-> CTL
    CTL -. "completion_status / 完成标志" .-> IO
```

读图要点：两个前端只接触 host_io 与 controller；host_io 内部持有固定 tag 表，统一
分配 entry、占用 mutex 并把 request 交给 controller。die 拓扑对前端不可见。

### 2.3 模块职责

| 模块 | 职责 | 契约 |
|---|---|---|
| Controller | 生命周期、入口校验、组提交、FLUSH / TRIM 异步 job | 初始化 / 提交入口 / 服务 / 撤销 |
| Request | 请求对象与完成闸门；FTL 组回调转 host 可见状态 | 组完成回调 / 超时标记 |
| Host IO | 固定 tag 表 + entry 分配/归还 + host mutex；submit 由前端直接调 controller | begin / end |
| CLI | UART CLI 解析、命令表、host IO 与诊断命令 | 轮询 / host 提交 / 互斥锁占用 |
| USB MSC | TinyUSB MSC 回调 + SCSI → controller 适配 | 任务 / 回调 |
| Runtime | 后台服务统一推进顺序 | runtime pump |
| Main | 启动编排 + 超级循环 | 主循环 |

模块依赖方向：**前端模块 → host_io → controller → FTL 公共接口**。FTL 不反向
引用 HIL；controller 只通过 FTL 的提交 / FLUSH / TRIM 接口交互。

### 2.4 主循环推进顺序

主循环：

```text
while (1) {
    栈哨兵检查;
    CLI 轮询;         // 解析并执行 CLI 命令
    runtime pump;     // 后台服务一次推进
}
```

runtime pump 的**固定顺序**：

```text
① FTL/FC 泵
   未 ready：FC 服务
   已 ready：全局 NAND 泵 + 完成表抽干；每个 die 后端推进服务（host 补发；后台调度由主循环的全局派发统一做）
② controller 服务（FLUSH / TRIM）
③ USB MSC 任务（检查在飞请求）
④ USB 设备任务（TinyUSB 协议栈）
⑤ timer 调度器
```

顺序不变量：**controller 必须在 USB 任务之前推进**，USB 前端才能在同一轮看到
完成标志并回 CSW / 回数据。CLI 的同步命令在自己的 handler 里调用同一个 runtime pump，
因此「CLI 等待」也走同一套顺序，不另抄一份。

---

<a id="s2-5" name="s2-5"></a>
### 2.5 运行时状态机与主机写路径

§2.4 给的是每轮顺序。本节回答两件事：**运行期在 while 里怎么循环**，以及**一条主机写
在各阶段把信息/数据放在哪、又从哪取、下发到哪**。

#### 2.5.1 外层生命周期（上电 → 终态）

```mermaid
stateDiagram-v2
    [*] --> RESET
    RESET --> INITIALIZING: main 启动编排
    INITIALIZING --> READY: 全部 die 后端 boot + controller 初始化通过
    INITIALIZING --> FAILED: 后端 / 拓扑 / NAND 初始化失败
    READY --> FAILED: 运行期致命错误（预留）
    READY --> ASSERT_CONSOLE: 断言 / abort
    INITIALIZING --> ASSERT_CONSOLE: 断言 / abort
    ASSERT_CONSOLE --> [*]: 复位
    FAILED --> [*]: 复位（运行期不自动重试）
```

这张图只描述**上电与终态**。进入 READY 之后不是“等某个状态”，而是下面这个循环。

#### 2.5.2 运行期：while 循环状态机（左输入 / 中循环 / 右下层）

相位本身不保存状态；真正的状态在各模块里跨轮存活（2.5.3）。左栏是输入源，中栏是每轮
固定相位，右栏是解析后下发到的下层与回执路径。

```mermaid
flowchart LR
    subgraph IN["输入"]
        direction TB
        HOST["PC Host<br/>CBW / WRITE 数据"]
        CLI["CLI 行输入<br/>wr / rd / tr / fl / test"]
        TICK["timer 到期"]
    end

    subgraph LOOP["主循环（while，每轮）"]
        direction TB
        A["① stack_guard_check"] --> B["② cli_service_poll<br/>解析 / 执行命令"]
        B --> C["③ ssd_runtime_pump"]
        C --> C1["3.1 ftl_service_pump<br/>fc_service + 完成抽干"]
        C1 --> C2["3.2 逐 die ftl_service<br/>写确认 / host 补发 / wbuf idle"]
        C2 --> C3["3.3 全局派发<br/>READ → WRITE → 后台 job → CP 步 → flush item"]
        C3 --> C4["3.4 controller service<br/>FLUSH / TRIM"]
        C4 --> C5["3.5 usb_msc_task<br/>检查在飞槽 / 回收完成 / 回 CSW"]
        C5 --> C6["3.6 usb_device_task<br/>TinyUSB 协议栈 / 回调"]
        C6 --> C7["3.7 timer_scheduler_poll<br/>bg credit / GC-WL 求值"]
        C7 -->|"下一轮"| A
    end

    subgraph OUT["下发 / 完成"]
        direction TB
        CTL["Controller<br/>入口校验 → 建 FTL 组"]
        FTL["FTL 设备级组<br/>pending groups[gi] / slots[]"]
        WB["wbuf / cache 写序列"]
        FC["FC 命令 / desc / buf 池"]
        NAND["NAND 页"]
    end

    HOST -->|"CBW + 数据（DMA 进 ring）"| C6
    CLI -->|"命令行"| B
    TICK -.->|"周期任务"| C7

    B -->|"wr/rd/tr/fl/wp/format：host_io → submit；test 走 FTL 层泵"| CTL
    C5 -->|"USB 槽回调：host_io → submit"| CTL
    CTL -->|"ftl_submit_read / write"| FTL
    C2 -->|"组 drain / 写确认"| FTL
    C3 -->|"host 阶段：READ → WRITE"| FTL
    FTL --> WB
    WB --> FC
    FC --> NAND

    NAND -.->|"完成 → ftl_op_drain"| C1
    FTL -.->|"组完成 → complete_flag"| C5
    C5 -.->|"CSW / 读数据"| HOST
    C4 -.->|"FLUSH / TRIM 完成"| CTL
```

循环约束：

- **主循环是唯一驱动源**：ISR 只置标志/计数，NAND、FTL、USB 的业务推进都在主循环上下文。
- **controller 服务先于 USB 任务**；否则前端同一轮看不到完成标志，CSW 时序会坏。
- 同步 CLI 命令（`wr/rd/tr/fl/wp/format`）在 handler 内重入同一个 runtime pump，
  等待期间 USB 仍被服务；`test` 是例外：只跑 FTL 层泵（timer + FTL/FC + 全局派发），
  不推进 controller/USB，跑破坏性用例前要拔掉主机。

#### 2.5.3 跨轮存活的状态

| 状态 | 所在结构 | 谁推进 |
|---|---|---|
| 主机请求 / 完成闸门 | host entry（固定 tag 表）+ `ssd_req_s`（`completion_status` / `complete_flag` / `group_done`） | 前端回调、组回调、`usb_msc_task` |
| FTL 设备级组 | 全局 pending：`groups[gi]`（lba / total / next / run_die / run_page / run_lba / outstanding / aggregate_status）与 `slots[]`（每个在飞子操作） | 全局派发的 host 阶段（group drain） |
| cache 写序列 | `cache_stream.seq`（active / kind / write.count / write_inflight / owner） | `ftl_service_pump` 抽完成、`ftl_service` 序列收尾、wbuf idle |
| 页打包窗口 | wbuf：`open` / `base` / `occupied` / `owners` / 8 个 FC buffer id | `wb_handle`（APPEND / FLUSH / DROP） |
| L2P 脏映射 | 每 die owner cache：CMT / line / `region_dirty_bitmap` | 写确认、L2P flush item |
| 元数据 / 恢复 job | CP handle（phase / epoch / barrier）、MD job、MIG job、Journal job | 全局派发 / 完成回调 / timer |
| USB 前端 | `usb_msc_slot`（state / session_gen / lba / offset / length / buf / ring 引用） | `usb_msc_task` / TinyUSB 回调 |

#### 2.5.4 一条主机写：控制信息与数据的落点、取用、下发

```mermaid
sequenceDiagram
    autonumber
    participant H as PC 主机
    participant U as TinyUSB / MSC 回调
    participant S as usb_msc_slot + 16 KiB chunk ring
    participant E as host entry + ssd_req
    participant C as controller
    participant G as FTL pending 组
    participant W as wbuf / cache 序列
    participant F as FC 命令 / desc / buf 池
    participant N as NAND
    participant L as L2P / Journal / BST

    H->>U: CBW + WRITE(10) 数据
    U->>S: DMA 进 ring（槽接管 buf）
    S->>E: host_io_begin：分配 entry（tag）+ 占 host mutex
    S->>C: submit（ssd_req：opcode / lba / count / buffer）
    C->>G: ftl_submit_write：建设备级组（lba / total / next）
    loop 每轮 runtime pump
        G->>W: host 组 drain：cache program 优先，否则 wbuf append
        W->>F: 数据拷入 FC buffer，建 desc / 命令
        F->>N: SQ → NAND 编程
        N-->>F: 完成
        F-->>W: ftl_service_pump 抽完成
        W->>L: 写确认：Journal → L2P（CMT / line）→ BST valid_count
        W-->>G: pending 子操作完成（outstanding--）
    end
    G-->>E: 组完成：group_status → completion_status / complete_flag
    E-->>S: usb_msc_task 看到完成标志
    S-->>H: CSW；host_io_end 释放 entry / mutex
```

| 阶段 | 信息 / 数据放在哪 | 谁取 | 下发到哪 |
|---|---|---|---|
| USB 接收 | `usb_msc_slot`（lba / offset / length / state）；数据在两块 16 KiB chunk ring | TinyUSB 回调 → `usb_msc_task` | ring → 槽 |
| 受理 | host entry（固定 tag 表）+ host mutex；`entry->request` 是 `ssd_req_s` | 前端回调 | controller submit |
| FTL 登记 | 全局 pending 的 `groups[gi]` + `slots[]`；组游标是 die-major（run_die / run_page / run_lba） | 全局派发的 host 阶段 | wbuf / cache 序列 |
| 数据落 FC | cache 序列：逐页拷入 FC buffer，desc 链成命令；wbuf：APPEND 时已拷入 FC buffer，窗口满 / 切换 / 空闲时编程 | group drain / `wb_handle` | FC SQ / HSQ → NAND |
| 完成记账 | 完成回调：Journal append → L2P（CMT / line）→ BST valid_count；组 `outstanding--` | `ftl_service_pump` 抽完成 + 逐 die `ftl_service` 的写确认步 | L2P / Journal / BST |
| 回执 | `aggregate_status` → `completion_status` → `complete_flag=1` | `usb_msc_task` | CSW 回主机，`host_io_end` 归还 |

补充：

- **写回执是早回执**：非 FUA 写在数据进 ring / 组受理后即可回 CSW；迟到失败置 deferred
  error，由下一条命令上报。FUA 写把回执推迟到组完成。
- **CLI 写**：`wr` 用 CLI 静态 pattern 缓冲，同样经 host entry → controller → FTL；
  handler 自己泵 runtime pump 等完成。`test` 直接调 FTL 接口，用测试缓冲，不经过 USB。
- **读路径**不同点：数据由 FTL 写进 ring 的 stage，`read_ready` 按 512 B 段置就绪位，
  `usb_msc_task` 只交付连续前缀（见 §7.1）。

---

<a id="s3" name="s3"></a>
## 3. 数据模型

### 请求对象的字段所有权

| 字段 | 写入者 | 读者 | 语义 |
|---|---|---|---|
| `opcode` | 前端 | controller | READ / WRITE / FLUSH / TRIM |
| `start_lba` / `block_count` | 前端 | controller | host 全局 LBA；count 是 IU 数（不是页数） |
| `buffer` / `buffer_size` | 前端 | controller / FTL | 主机数据缓冲与容量；controller 入口校验 |
| `group_status` / `group_done` | FTL 组回调 | 请求完成闸门 | FTL 组完成状态；超时后 can_release 等 group_done |
| `start_ms` / `timed_out` | 提交入口 / 超时标记 | 前端 reclaim | 请求级 deadline；迟到完成不得改状态 |
| `io` | controller | FTL | 设备级组提交模板；`lba` / `buffer` / `count` / `cmd_remaining` 一次填好 |

完成状态与完成标志单独在下方说明，避免两处重复。完成标志、组状态与超时标志都是
普通字段：前端轮询与完成写入都在主循环上下文，本仓没有完成中断，不需要 `volatile`。

### host entry、tag 与 owner

host_io 内部的 host 请求表是**固定 tag 表**，不是命令队列，也不是 NVMe SQ / CQ 的软件模型：

```text
host entry（tag = 下标）  ≈ SQ slot / command tag
entry->request            ≈ 已解析的主机请求
request.complete_flag     ≈ CQ 条目（前端轮询）
owner                     ≈ 提交队列来源（USB / CLI）
```

- 表项数固定为 `SSD_HOST_ENTRY_NUM`，并维护 `used` 计数；
- `tag` 恒等于数组下标，分配时写入；
- entry 的 `owner` 只记录归属，不参与调度；**跨前端互斥**由 host mutex 承担（§6.1），
  二者不是同一套判据；
- 表满时 `host_io_begin` 返回 `SSD_STATUS_BUSY`，前端按「资源耗尽」拒绝或重试；
- entry 只由 `host_io_begin` 分配、`host_io_end` 归还；表原语（alloc/free）是
  host_io 内部 `static`，USB 槽与 CLI pending 只持有自己的 `host_io_s`（CLI `wp`
  是不建 entry 的例外）。

### 完成状态与完成标志

| 字段 | 写者 | 典型写点 | 读者 | 约束 |
|---|---|---|---|---|
| `group_status` | FTL | 组完成时写 | `ssd_request_group_complete` | 只描述 FTL 组，不得写成 host 可见状态 |
| `group_done` | HIL | 组回调 | `can_release` | 超时后仍须等它为真才能归还 entry |
| `completion_status` | 仅 HIL | 提交初始化、超时终态、组回调转写 | 前端 / host | 迟到完成不得覆盖 TIMEOUT |
| `complete_flag` | 仅 HIL | 同步完成 / 超时 / 组回调 | 前端轮询 | 必须在 `completion_status` 之后置 1（I3）；**唯一完成信号** |

状态链：FTL 组完成把状态写进 `group_status` 并调用 `ssd_request_group_complete`；
回调置 `group_done`，未超时时先写 `completion_status = group_status`，再置
`complete_flag`。超时路径先写 `completion_status = TIMEOUT` 并置完成标志；此后到达的
组完成只置 `group_done`，**不得**改写 host 可见状态。规则见 §8.1 的 I3 / I10。

### 组提交与 io 模板

一条 host 请求只调用一次 FTL 读 / 写提交，长度交给 FTL；**plane 配对、die-major
page run、cache 序列**都由 FTL 决定。`request->io` 是**跨命令复用**的模板：

- `io.on_complete = ssd_request_group_complete`，`io.on_complete_ctx = request`；
- `io.status_out = &request->group_status`，不是 host 可见的 `completion_status`；
- `io.read_ready` 直接接前端的页就绪回调；USB 流式读按 ready_mask 只交付全局
  LBA 前缀，因此多 die die-major 完成不会越过未就绪段；
- `cmd_remaining` 记录同一 SCSI 命令在本请求之后还剩的 LBA；FTL 用它判断 cache
  序列 END 落点；
- 缓冲区步进按 `FTL_IU_BYTES`（1 LBA = 1 IU = 512 B）。

### 表示链速查（六行契约）

```text
1. 坐标：host 全局 LBA（DWORD；512 B IU ⇒ 2 TiB 地址空间）+ block_count（DWORD，单位 = IU = 512 B）；
         buffer 是主机字节缓冲（READ 回填 / WRITE 数据源）。
2. 表：固定 tag 表；entry 内含 host request；tag = 数组下标；owner = 前端。
3. 计数：table.used（上界 = 表深度）；request.group_done（FTL 组完成一次）。
4. 归属：HIL 层；entry 由前端分配、完成由前端释放；FTL 只写 group_status；
        completion_status / complete_flag 只由 HIL 写。
5. 表示链：opcode → host request → host entry → host_io（分配 / mutex / submit）
        → controller → FTL group → 前端轮询完成标志。
6. 判据：主流 NVMe 的 SQ slot / command tag / CQ entry 在本仓按 BOT 串行简化；
        层归属按 fc_nand_design.md §6.2.2。
```

---

<a id="s4" name="s4"></a>
## 4. 提交路径

### 4.1 总流程

这张图回答：一条命令从前端进入 controller 后，按 opcode 分到哪条路径、失败出口在哪。
图只覆盖经 controller 的请求；CLI `wp` 直连 FTL，见 §6.1。

```mermaid
flowchart TD
    A["前端解析命令"] --> B["host_io begin<br/>分配 entry / 占 mutex（§6.1）"]
    B --> C["填 host request<br/>opcode + lba + count + buffer"]
    C --> D["controller submit"]
    D --> E{"opcode"}
    E -->|"READ / WRITE"| F["入口校验<br/>状态 / LBA 区间 / block_count / buffer"]
    F --> G["填 io：lba / buffer / count / cmd_remaining"]
    G --> H["一次设备级 FTL 读/写提交<br/>FTL 建一个完成组"]
    E -->|"FLUSH"| J{"flush_req 已占用?"}
    J -->|"是"| K["SSD_STATUS_BUSY"]
    J -->|"否"| L["为每个 die 后端启动 FLUSH<br/>再登记 flush_req"]
    E -->|"TRIM"| M{"trim_req 已占用?"}
    M -->|"是"| K
    M -->|"否"| N["校验 LBA 范围<br/>登记 trim_req / trim_lba / trim_started"]
    E -->|"未知"| P["SSD_STATUS_NOT_SUPPORTED"]
    H --> O["返回 OK / 同步错误<br/>异步错误走组完成回调"]
```

读图要点：

1. READ / WRITE 的失败可能**同步**（FTL 入口拒绝）或**异步**（组已受理）；
2. FLUSH / TRIM 只登记状态并立即返回，完成由 controller 服务每轮推进；
3. 未知 opcode、入参非法都在 controller 提交入口同步拒绝，并置完成标志；
4. `host_io_begin` 在 mutex 被占用 / 请求表满时返回 `SSD_STATUS_BUSY`：USB 保持
   `WAIT_MUTEX` 重试，CLI 直接报 busy；已分配的 entry 保留到 `host_io_end`。

### 4.2 controller 状态机与入口准入

```mermaid
stateDiagram-v2
    [*] --> RESET
    RESET --> INITIALIZING: 初始化
    INITIALIZING --> READY: 全部 die 校验通过
    INITIALIZING --> FAILED: 缺槽 / 拓扑不符
    READY --> FAILED: 运行时致命错误（预留）
    FAILED --> [*]
```

读图要点：

1. 初始化逐个 die 校验槽位与拓扑，全部通过才 `READY`，任一失败进 `FAILED`；
2. 非 `READY` 状态下提交入口拒绝请求，返回 `SSD_STATUS_INVALID_ARGUMENT`；
3. 非法转换被忽略（保持现态）；`FAILED` 不响应任何转换。

实现要求**全部 die 都有 FTL 后端**（全 die 非空；稀疏拓扑不实现）。

HIL 是 host 入口，host 输入按不可信处理——来源是主机 / 介质 / 命令行的数据一律先校验
再用：

| 校验 | 位置 | 失败返回 |
|---|---|---|
| controller 状态 | 提交入口 | `SSD_STATUS_INVALID_ARGUMENT` |
| `block_count == 0` | 提交入口 | `SSD_STATUS_INVALID_ARGUMENT` |
| LBA 区间越界 | LBA 区间校验 | `SSD_STATUS_OUT_OF_RANGE` |
| `buffer_size ≥ block_count × 512 B` | 提交入口 | `SSD_STATUS_INVALID_ARGUMENT` |
| `buffer == NULL` | 提交入口 | `SSD_STATUS_INVALID_ARGUMENT`（READ / WRITE） |
| FLUSH / TRIM 单飞行 | 提交入口 | `SSD_STATUS_BUSY` |
| 未知 opcode | 提交入口 `default` | `SSD_STATUS_NOT_SUPPORTED` |

容量口径：`host_lba_max` 是**运行时**上限（按实际坏块扣减），不是编译期 `FTL_LBA_MAX`；
L2P 表仍按 `FTL_LBA_MAX` 定尺寸。这是本仓自拟的容量折中：主流是固定容量 + OP 吸收坏块，
不动态缩容。

**启动序列与容量定稿**（主机可见之前完成，顺序不能换）：

1. FTL 逐 die 后端 boot：recover 回填 free / open / spare 池与映射；
2. controller 初始化：校验每个 die 都有后端、拓扑与归属一致，通过后进 `READY`；
3. 定稿运行时 LBA 上限 `host_lba_max`（按 FTL 报告的实际坏块扣减，必须在 recover 之后）；
4. 空白介质补默认 MBR：LBA0 已有引导签名或已有非零数据则保持，不覆盖用户布局；
   仅当 LBA0 全零（格式化后未映射）才写默认 MBR；
5. 之后才初始化 USB 设备栈、允许主机枚举。

容量**定稿于 boot、运行期不变**；改容量需要重新上电。默认 MBR 只解决「新盘未格式化
时主机看不到分区」的问题，不解析文件系统。

### 4.3 READ / WRITE 组提交

组提交的步骤与不变量：

1. controller 先填 `io`：`lba` / `buffer` / `count` / `cmd_remaining`；
2. `io.on_complete = ssd_request_group_complete`，`io.status_out = &group_status`；
3. 一次调用设备级 `ftl_submit_read` / `ftl_submit_write`（只收 `io`，不选后端）；
   FTL 按首 LBA 的 region owner 选 home 后端（只决定元数据/调度归属），建一个设备级
   组，按 die-major page run 下发子操作；组由设备唯一 scheduler 派发（HIL 不参与）；
4. 组完成回调置组完成标志，并把 FTL 组状态转写为 host 可见状态与完成标志；
5. 返回值的语义：

| 情形 | 返回 | 完成标志 |
|---|---|---|
| FTL 已建组 | `SSD_STATUS_OK` | 通常 0；组可能同步完成（如全未映射读） |
| FTL 瞬态背压（`FTL_AGAIN`） | `SSD_STATUS_BUSY` | 1（同步完成） |
| FTL 永久失败 / 入参非法 | 具体错误 | 1（同步完成） |
| opcode 不支持 | `NOT_SUPPORTED` | 1 |

判据：**只要 FTL 组未完成（`group_done == false`），调用者就不能释放请求对象或数据
缓冲**。资源归属见 §8.3，请求生命周期见 §8.1 的 I1。

### 4.4 FLUSH / TRIM 异步登记

- **FLUSH**：submit 校验单飞行后，对每个 die 后端调 `ftl_flush_begin`，再登记
  `flush_req`；立即返回 `OK`。controller 服务每轮对全部 die 调 `ftl_flush_step`，
  全部落定才回执。host 回调（USB 任务内）因此不自旋，USB 事件队列不会被饿死。
- **TRIM**：submit 校验范围并登记 TRIM 请求指针、起点游标与「未开始」标志；
  controller 服务每轮按 **die 段**调 `ftl_trim_begin/step`，全部完成后回执。
- 两者都是**单飞行**：同类请求已有一条在飞时返回 `SSD_STATUS_BUSY`。

---

<a id="s5" name="s5"></a>
## 5. 完成路径

### 5.1 数据请求的组完成

```mermaid
sequenceDiagram
    autonumber
    participant F as 前端
    participant C as Controller
    participant T as FTL

    F->>C: 提交请求（已占 host mutex）
    C->>C: 入口校验：状态 / LBA 区间 / buffer
    C->>T: 一次设备级提交（io.on_complete = group_complete）
    T->>T: 建组 → die-major page run → 子操作下发
    T-->>C: 组完成：写 group_status，回调 group_complete
    C->>F: 未超时 → completion_status = group_status，置完成标志
```

读图要点：

1. `group_status` 是 FTL 组的输出，`completion_status` 是 host 可见结果，两者不能混写；
2. 组完成回调置 `group_done`；已超时时只置 `group_done`，不改 host 可见状态；
3. 一条 host 请求 **恰好调用一次**组完成回调。

关键契约：

- `completion_status` 只由 HIL 写：提交初始化、超时标记、组完成回调；
- 前端只以完成标志为完成判据；完成查询要求请求非空。没有请求时，调用者先判
  「无请求」，不要把 NULL 交给完成查询（H55/H58：NULL 不承载状态）。

### 5.2 FLUSH 的完成

FLUSH 服务每轮：

1. 对**全部** die 后端调 `ftl_flush_step`；
2. 任一个未完成 ⇒ 本轮返回，下一轮继续；
3. 全部完成 ⇒ 若未超时，写 `completion_status = SSD_STATUS_OK` 并置完成标志；
   随后清 `flush_req`（已超时的请求由超时路径撤销并摘除指针，保持 `TIMEOUT`，见 §8.4）。

不变量：**必须先推进全部 die 再判完成**。某一后端未完成时直接 return，会让后面的
后端永远得不到推进（多 die 下 FLUSH 卡死）。

### 5.3 TRIM 的完成

TRIM 服务每轮处理一个 **die 段**：

1. 取当前游标的 owner 段终点（`ftl_lba_region_owner_die` 相同的最长连续区间）；
2. 未开始时调 FTL TRIM 开始；`FTL_AGAIN` ⇒ 下一轮重试；
3. FTL TRIM 推进；`FTL_AGAIN` ⇒ 下一轮继续；
4. 完成后推进游标到段终点；全部到终点时，若未超时则置 `completion_status = OK`
   与完成标志，超时请求保持 `TIMEOUT`（见 §8.4）。

TRIM 没有 **host 侧** cancel 接口：未超时时推进到 FTL 自身收尾；请求级超时（§8.4）
由 controller 中止当前 die 的 TRIM job，并立即摘除 `trim_req`。

### 5.4 FLUSH 撤销

FLUSH 撤销用于主机复位 / 拔出与 FLUSH 超时（§8.4）：

- 摘掉 `flush_req` 回执指针；
- 对每个 die 后端调 `ftl_flush_abort` 清 job 标志；
- **不回滚数据操作**；数据槽有自己的异步路径。

不撤销会造成：旧 job 在请求对象被复用后才完成，把回执写到新请求上。

---

<a id="s6" name="s6"></a>
## 6. 前端与并发

### 6.1 host mutex

同一时刻只允许**一个 host 前端**向 controller / FTL 提交命令，避免调试命令与 PC 文件
系统操作互相插队。互斥锁是 host 请求表内的**唯一跨前端状态**（当前 owner + 占用计数），
只经 acquire / release 两个入口修改。USB / CLI pending 都通过 `host_io_begin` /
`host_io_end` 占用和释放；CLI `wp` 是直连 FTL 的例外，直接操作同一 mutex。

| 前端 | 占用点 | 释放点 |
|---|---|---|
| USB MSC | 槽创建时 `host_io_begin`；未取得 mutex 则保持 `WAIT_MUTEX` 排队（entry 已分配，同前端多槽共享计数） | 槽归还 `FREE` 时 `host_io_end` |
| CLI `wr` / `rd` / `tr` / `fl` | `host_io_begin` 成功后提交 | 完成 / 超时回收时 `host_io_end` |
| CLI `wp` | 参数校验后直接 acquire（直连 FTL，不建 host entry） | 全部组完成后 release |

规则：同一前端可重复占用（计数递增）；另一前端只能在计数归零后占用。
USB 槽在 `WAIT_MUTEX` 期间保持排队，mutex 释放后由 USB MSC 任务重试 `host_io_begin`。
CLI `wp` 虽绕过 controller 直接调 FTL 写提交（为了在飞多个组把页打包写缓冲填满），
也占用同一 mutex，因此不需要「`wp` 是否计入 CLI busy」这类第二判据。

### 6.2 CLI 前端

- CLI 同一时刻最多一条在飞请求；handler 提交后，CLI 等待自旋 runtime pump +
  CLI pending 回收 + 看门狗喂狗，完成后打印并 `host_io_end`；
- 命令级早拒只在 dispatcher **一处**执行（`CLI_FLAG_BUSY` ⇒ mutex 被占用时立即报错）；
  权威占用由 `host_io_begin` 完成，各 handler 不再自查对方状态；
- `wp` 有自己的在飞计数（直连在飞计数）与完成回调，但泵仍是 runtime pump。

命令清单与执行语义见 [`common/cli.md`](common/cli.md)。

### 6.3 USB MSC 前端与 SCSI 映射

USB MSC 把主机的 SCSI 命令映射到 host request。v1 的命令子集：

| SCSI 命令 | HIL 语义 |
|---|---|
| `INQUIRY` / `TEST UNIT READY` / `REQUEST SENSE` / `MODE SENSE(6)` | 协议栈或前端本地处理 |
| `MODE SELECT(6/10)` | 接受并忽略（本仓没有可配置的 mode page；回 ILLEGAL REQUEST 会让主机误判为不支持该命令） |
| `READ CAPACITY(10)` | 返回运行时 `host_lba_max` 与 512 B 块长 |
| `READ(10)` / `WRITE(10)` | READ / WRITE host request；1 LBA = 1 个 512 B 块 |
| `SYNCHRONIZE CACHE(10/16)` | FLUSH |
| `UNMAP(0x42)` | 逐 range 的 TRIM，全部 range 完成后才回 CSW；单条命令最多 16 个 range，超出按参数非法拒绝（不截断） |
| WRITE(10) FUA 位 | 该写命令在 FTL 完成后才回执 |
| 其余 opcode | ILLEGAL REQUEST（`CHECK CONDITION`）；不静默成功 |

`SYNCHRONIZE CACHE` 不要求 host mutex 空闲：写 chunk 还在 FTL 完成前，主机可以紧跟
一条 FLUSH 并排队；屏障语义由 FTL 的 FLUSH 保证。

**BOT 的单命令约束**：Bulk-Only Transport 的状态机是 CBW → data → CSW；同一个接口
同时只有一条命令，下一条 CBW 必须等上一条 CSW。提供命令队列的是 UAS；本平台是
USB 全速 + BOT，协议栈只实现 BOT MSC class，没有 SQ/CQ/doorbell。BOT / UAS 的
完整对照见 [`storage_controller_design.md`](storage_controller_design.md) §6.2 与
[`controller_target_features.md`](controller_target_features.md) §3.3.4。

因此 host 侧无法让多条命令同时在飞；但同一条 WRITE 的两个 chunk 可以同时在飞，
FTL 内部也能把一条大请求拆成多个子操作。二者的区别：**host 命令串行，设备内部并行**。

USB 前端的槽状态机：

```mermaid
stateDiagram-v2
    [*] --> FREE
    FREE --> WAIT_MUTEX: 命令到达，参数已解析
    WAIT_MUTEX --> IN_FLIGHT: host mutex 可用 / 分配 entry 并提交
    WAIT_MUTEX --> FREE: 超时 / 会话代次变化 / TinyUSB 未就绪
    IN_FLIGHT --> FREE: 完成且可释放
    IN_FLIGHT --> FREE: FLUSH 槽会话结束（撤销后）
```

读图要点：

1. `WAIT_MUTEX` 槽未提交 controller。**会话代次变化**导致的归还不配异步完成
   （TinyUSB 已清 `pending_io`）；超时、提交失败、TinyUSB 未就绪（挂起）必须按原
   ASYNC 配对 `ERROR`，否则协议栈的 pending 状态永远落不下来（§6.7）；
2. `IN_FLIGHT` 数据 / UNMAP 槽不能取消，必须等 FTL 完成（会话已变则按代次丢弃结果）；
3. `IN_FLIGHT` FLUSH 槽可撤销 controller job 后立即归还。

槽位构成：两个数据槽（各持一块 chunk 环缓冲引用 + 一个 host request）+ 一个控制槽
（FLUSH / UNMAP，无数据缓冲）。控制槽存在的理由：两个写 chunk 都在飞时，主机紧跟的
SYNCHRONIZE CACHE / UNMAP 仍能排队并异步完成，而不是被 host busy 门拒掉。

### 6.4 槽、ring 与缓冲并发

- **chunk ring**：两块预分配的环缓冲，协议栈与槽各持一个引用；两者都释放才归还，
  归还后唤醒等待缓冲的协议栈。缓冲容量与对齐由平台配置决定，见
  [`controller_target_features.md`](controller_target_features.md) §3.2.5。
- 数据槽接管 ring 引用后提交 WRITE；FTL 直接消费该块，不再做 bounce 拷贝。
  ring 块必须活到该槽的 FTL 完成（FTL 可能因背压延后消费）。
- READ 先取一块 ring 交给 FTL；FTL 把页数据直接写进该块的 stage，按 512 B 段置就绪位。
  整 chunk 发完且组完成才归还 ring。
- 槽与 ring 引用活到 **FTL 组完成**（本页编程完成并回执组状态）；组完成后释放槽并
  归还 host mutex。FTL 的 cache 序列本身可能继续开着（空闲 / 下一条命令 / FLUSH 触发
  padding END 才收尾），但这是序列生命周期，不再占用槽或 mutex。
- 主机复位 / 拔出时在飞槽标记丢弃（会话代次变化）：完成后只收尾，不交付数据，并归还
  ring 引用。
- 不支持多 LUN；UNMAP 逐 range 走 controller 的异步 TRIM，全部 range 完成后才回 CSW，
  保证与后续写的顺序（命令子集见 §6.3）。

**ring 引用生命周期**

```mermaid
flowchart LR
    F["free<br/>cls=0 slot=0"] -- "xfer_buf_get" --> C["class 持有<br/>cls=1 slot=0"]
    C -- "写槽接管 / 读 stage" --> B["class + slot<br/>cls=1 slot=1"]
    B -- "协议栈 put" --> S["slot 持有<br/>cls=0 slot=1"]
    S -- "槽完成 / 会话丢弃" --> F
    C -- "reset / 错误" --> F
```

读图要点：读流式的 stage 由 slot 引用保到整 chunk 完成；逐 partial 的 put 只清 class
引用，不能提前释放 ring。

### 6.5 READ 流式与 WRITE 直写

**READ 流式交付**

```mermaid
sequenceDiagram
    autonumber
    participant H as Host
    participant U as TinyUSB
    participant M as USB MSC 前端
    participant F as FTL
    H->>U: READ(10)
    U->>M: 读回调（取 ring chunk）
    M->>F: 提交读请求
    loop 每页 / 子操作就绪
        F-->>M: page ready（512 B 段）
        M->>M: 标记就绪位，取连续前缀
        M-->>U: 异步完成（partial）
    end
    F-->>M: 组完成
    M-->>U: 剩余 partial / 整 chunk 完成
    U-->>H: data + CSW
```

读图要点：读错误后剩余 partial 直接报错，不能返回部分成功。

**WRITE 直写 ring**

```mermaid
sequenceDiagram
    autonumber
    participant H as Host
    participant U as TinyUSB
    participant M as USB MSC 前端
    participant F as FTL
    H->>U: OUT data chunk
    U->>M: DMA 到 ring，写回调（ASYNC）
    M->>F: 提交写；槽接管 ring
    M-->>U: 提交即回执（非 FUA）
    U-->>H: CSW success
    F-->>M: 页编程 / 确认完成
    M->>M: 释放槽与 ring 引用
```

读图要点：WRITE 的 ring 块在 FTL 消费完之前不能归还；host 的提前回执不等于 FTL
已经释放 ring。

**从 FTL 完成到 CSW（三级完成链）**

一条 SCSI 命令在设备内经过三层完成，三个层级不能混为一谈：

| 层级 | 完成事件 | 推进者 | 可见结果 |
|---|---|---|---|
| FTL | 子操作完成 / 组收尾 | FTL → group_complete | 写 `group_status` |
| HIL | 组完成回调 | group_complete → `complete_flag` | `completion_status` 定稿（未超时） |
| SCSI | 本命令最后一个 chunk 的传输完成（非 FUA 写例外：提交即回执） | USB 前端 → 异步完成 → TinyUSB | CSW + sense |

- 一条 SCSI CDB 的数据相可以大于一个 chunk 缓冲：协议栈每 16 KiB 调一次 class 回调，
  USB 前端把**每个 chunk** 当成一条 host request。因此一条命令 = N 次 controller 提交，
  CSW 只在**最后一个 chunk** 完成后发出。
- `cmd_remaining` 记录**本请求之后**同一 host 命令还剩多少 LBA（本 chunk 余量 +
  chunk 内后续请求），让 FTL 判断 cache 序列的 END 落点；传输 chunk 的边界不是
  FTL 的序列边界。
- READ 的 partial 回执只是 chunk 内的数据交付，不表示 host request 完成；WRITE 非 FUA
  的 chunk 回执发生在提交时，FTL 组完成只回收槽与 ring。
- 所以「host 看到 CSW」可以早于、也可以晚于某条 host request 的 `complete_flag`；
  两者是不同层级的完成，不能用同一个标志判断。

### 6.6 volatile write cache 与 deferred error

USB 写路径按主流 SSD 的 **volatile write cache (VWC，易失写缓存)** 语义：

| 路径 | 回执时机 | 失败上报 |
|---|---|---|
| WRITE(10) 非 FUA | **提交即回执**，主机可立刻发下一段 / 下一条命令 | 回执后的失败置 **deferred error**，由后续能承载状态的命令以 MEDIUM ERROR / WRITE ERROR sense 报一次 |
| WRITE(10) FUA | FTL 完成才回执 | 本条命令直接 CSW failed，不置 deferred |
| READ(10) | FTL 页就绪 → ring partial 交付 → 整 chunk 完成 → 回执 | 本条命令 |
| SYNCHRONIZE CACHE | FLUSH job 完成 | 本条命令 |
| UNMAP | 内部 FLUSH 屏障 + 逐 range TRIM，全部完成才回 CSW | 本条命令 |

VWC 让 cache 序列可以跨 host 命令连续（FTL 只在 Journal 顺序页满 / block 头 / 空闲 /
LBA 不连续时主动收尾）。deferred error 是对 SCSI deferred error 的近似，不是完整实现。

`cmd_remaining`：同一 SCSI 命令在**本请求之后**还剩多少 LBA（本 chunk 余量 +
chunk 内后续请求），FTL 只用它判断 cache 序列的 END 落点；传输段本身的边界不是
FTL 的序列边界。

早回执后失败的结论可能只存在于 FTL 的粘性标志里，所以 USB 前端取 deferred error 时
必须先问 FTL 各 die 后端的粘性标志，再检查 USB 前端自己的标志（非 FUA 写组完成失败时置位，由下一条
能承载状态的命令消费一次）。

**SSD 状态 → SCSI sense**：

| SSD 状态 | sense key | ASC |
|---|---|---|
| `INVALID_ARGUMENT` / `NOT_SUPPORTED` | ILLEGAL REQUEST | `0x24` invalid field in CDB |
| `OUT_OF_RANGE` | ILLEGAL REQUEST | `0x21` LBA out of range |
| `TIMEOUT` | ABORTED COMMAND | `0x00` no additional information |
| `NO_SPACE` / `IO_ERROR` / 其它 | MEDIUM ERROR | 写 / FLUSH `0x0C`；读 `0x11` |

UNMAP 的参数错误另用 ILLEGAL REQUEST 的 parameter list / LBA out of range 变体；
所有 sense 只描述本条命令，deferred error 由后续命令单独报一次。

### 6.7 会话代次与拔出 / 复位

**会话代次（session generation）**：TinyUSB mount 回调 / umount 回调各推进一次；
bus reset 必然重新枚举并走到 mount，因此不需要 ISR 参与应用状态机。会话代次的消费：

- `WAIT_MUTEX` 槽直接归还（未提交，无 controller 请求；不调异步完成）；
- `IN_FLIGHT` FLUSH 槽撤销 controller job 后立即归还；
- `IN_FLIGHT` 数据 / UNMAP 槽保留到 FTL 完成，完成路径按代次判 stale 并丢弃结果
  （不配对异步完成，避免误配给新会话的命令）；
- TinyUSB 未就绪（挂起，会话未变）：命令作废并按原 ASYNC 配对。

### 6.8 TinyUSB 异步回调模型

USB 协议栈选用 TinyUSB（选型理由见 §9.3）。前端按它的异步模型工作：

1. MSC 回调提交请求后返回 ASYNC 返回码（协议栈保持 pending 状态）；
2. 主循环每轮先跑 FTL 服务与 controller 服务，再由 USB MSC 任务检查完成标志；
3. READ 由 FTL 把页数据直接写进 ring stage，按 512 B 段置就绪位；协议栈取连续就绪
   前缀通过异步完成回调交付当前 chunk；**全部 chunk 完成后**才由协议栈发 CSW。
   WRITE 的 ring chunk 由槽接管后交给 FTL，不再 bounce 拷贝。

> [!WARNING]
> 不要把 ASYNC 返回码改成 BUSY：TinyUSB 会在同一个任务调用里立即重入回调，单线程
> 主循环下 FTL 得不到推进机会（饿死）。

---

<a id="s7" name="s7"></a>
## 7. 端到端场景

这一节把 §4 ~ §6 的机制串成一条线：每条命令从哪进、经过谁、在哪完成、失败怎么回。

### 7.1 一条 READ(10)

```mermaid
sequenceDiagram
    autonumber
    participant H as PC Host
    participant U as TinyUSB
    participant M as USB MSC 前端
    participant C as Controller
    participant T as FTL
    H->>U: CBW + READ(10)
    U->>M: 读回调
    M->>M: 占 host mutex / 分配 entry / 填请求
    M->>C: 提交
    C->>C: 入口校验 + 填 io
    C->>T: 一次提交（FTL 建组，die-major 下发）
    T-->>M: 页就绪（逐子操作）
    M->>M: 标记 ring 就绪位，取连续前缀
    M-->>U: 异步完成（partial）
    U-->>H: data
    T-->>C: 组完成（group_status）
    C->>M: 组回调 → completion_status / 完成标志
    M->>M: 释放 entry / 释放 mutex
    U-->>H: CSW
```

关键点：READ 的数据按页 / 段流式交付；完成标志只表示「FTL 组完成」，
不代表主机已经收完数据。多 die 完成顺序是 die-major，USB 按 512 B 就绪位图
只交付全局 LBA 前缀。

### 7.2 一条 WRITE(10)

```mermaid
sequenceDiagram
    autonumber
    participant H as PC Host
    participant U as TinyUSB
    participant M as USB MSC 前端
    participant C as Controller
    participant T as FTL
    H->>U: CBW + WRITE(10)
    U->>M: 写回调（DMA 填 ring）
    M->>M: 占 host mutex / 分配 entry / 槽接管 ring
    M->>C: 提交
    C->>C: 入口校验 + 填 io
    C->>T: 一次提交（FTL 建组）
    M-->>U: 提交即回执（非 FUA）
    U-->>H: CSW
    T-->>C: 组完成
    C->>M: group_status → 完成标志
    M->>M: 释放 ring 引用 / entry / mutex
```

关键点：host 看到的 CSW 可能早于 FTL 完成；ring 块与 entry 必须活到 FTL 完成。
FUA 写把回执推迟到 FTL 完成，失败直接回 CSW failed。

### 7.3 一条 SYNCHRONIZE CACHE / UNMAP

- **SYNCHRONIZE CACHE**：前端提交 FLUSH，controller 每轮推进全部 die 后端；全部
  完成后置完成标志，前端回 CSW。它在写序列中充当缓存屏障。
- **UNMAP**：前端把多个 range 转成一条 TRIM 请求；controller 每轮推进一个 die 段；
  全部 range 完成后才回 CSW，保证调用之后的写不会越过这些 range 的解除映射。

### 7.4 CLI `wr` / `rd` / `wp`

- `wr` / `rd` / `tr` / `fl` 走与 USB 相同的 controller 提交路径，但 handler 在提交后
  自旋 runtime pump，直到完成标志置位，然后打印结果并归还 entry。
- `wp` 直连 FTL 写提交，用多个组把页打包写缓冲填满；它仍占用 host mutex，因此 USB
  前端会在它完成前排队。
- CLI 命令与 USB 命令不会同时提交 controller；这是 host mutex 的职责，不是两套
  busy 判据。

### 7.5 超时与拔出收尾

- 请求超过 deadline 时，HIL 只做两件事：标记超时并置完成标志；**延迟释放**资源，
  等可释放判据为真。
- 拔出 / 复位推进会话代次：未提交的槽立即归还；数据槽等 FTL 完成后丢弃结果；
  FLUSH 槽撤销 controller job 后归还。
- 迟到完成不得覆盖超时状态，只置 `group_done`。完整规则见 §8.4。

---

<a id="s8" name="s8"></a>
## 8. 失败语义与不变量

### 8.1 不变量

| 编号 | 不变量 | 执行点 | 破了会怎样 |
|---|---|---|---|
| I1 | 请求对象与数据缓冲必须活到完成标志置位；发生过超时还必须活到可释放判据为真 | 前端；controller 注释契约 | 在飞组持有悬垂指针 ⇒ 释放后使用 / 数据踩踏 |
| I2 | host entry 由分配它的前端在完成后释放，且恰好一次 | USB 槽释放 / CLI pending 回收 | 表泄漏或重复归还 |
| I3 | 先写 `completion_status`，再置完成标志 | 所有完成点 | 前端看到「完成」但状态仍是旧值 |
| I4 | 每条 host 请求恰好一次 FTL 组完成回调 | FTL 组完成契约 | 组永不完成或提前释放 |
| I5 | FLUSH / TRIM 同类单飞行 | 提交入口 | 回执指针被覆盖，旧请求永远完不成 |
| I6 | FLUSH 每轮推进全部 die 后端 | FLUSH 服务 | 后面的后端得不到推进 ⇒ FLUSH 卡死 |
| I7 | `io` 模板每次提交前完整填写 | controller | 下一条命令继承上一条的剩余长度 / 缓冲 |
| I8 | 两个 host 前端不同时提交 controller | host mutex（单一互斥锁） | 调试命令与 PC IO 互相插队，破坏当前 FTL 的近串行时序假设 |
| I9 | VWC 回执后的写失败必须记录 deferred | USB 槽完成 | 静默丢错误，主机不知道数据没落盘 |
| I10 | `completion_status` 只由 HIL 写；FTL 只写 `group_status` | 提交初始化 / 超时 / 组回调 | 迟到完成覆盖 TIMEOUT，主机看到成功 |

### 8.2 状态码语义

| 值 | 含义 | HIL 中的典型来源 |
|---|---|---|
| `SSD_STATUS_OK` | 成功 / 已受理 | 提交受理、完成成功 |
| `SSD_STATUS_INVALID_ARGUMENT` | 入参 / 状态 / 缓冲 / 长度非法 | controller 入口校验 |
| `SSD_STATUS_OUT_OF_RANGE` | LBA 区间越界 | controller 入口校验 |
| `SSD_STATUS_NO_SPACE` | 写路径资源不足 | FTL 组提交失败（写） |
| `SSD_STATUS_IO_ERROR` | 设备侧失败 | FTL 组提交失败（读）、TRIM 失败 |
| `SSD_STATUS_NOT_SUPPORTED` | 未知 opcode | 提交入口 `default` |
| `SSD_STATUS_BUSY` | 同类请求已有在飞 | 第二条 FLUSH / TRIM |
| `SSD_STATUS_TIMEOUT` | 请求超过 `SSD_REQUEST_TIMEOUT_MS` | 请求级 deadline（§8.4） |

注意：**FTL 已建组后的失败走组状态**，返回 `OK` 只表示已受理，最终错误只出现在
`completion_status`。这是 HIL 的异步契约，不是错误被吞掉。

### 8.3 失败后的资源归属

- FTL 组提交失败：没有组在飞，controller 同步置完成标志；
- 组已建：错误由 `group_status` 携带，组完成后回执；
- 前端放弃（复位 / 拔出）：会话代次推进，旧槽标 stale；`WAIT_MUTEX` 立即归还，
  FLUSH 槽撤销 controller 回执，数据操作完成后丢弃、不回滚；
- host 请求表满：命令被拒绝，不分配 entry；
- FLUSH / TRIM 在飞：返回 `BUSY`，请求对象立即完成，前端自行释放。

### 8.4 请求级超时与尽力中止

**起点与判据**：每个请求在提交入口记录 `start_ms`；前端按 `SSD_REQUEST_TIMEOUT_MS`
判断是否超时。USB 槽在 `WAIT_MUTEX` 排队时以命令到达时刻计时，避免「还没提交就无限
等待」。

**超时回执**：只做两件事：

1. 标记超时：置 `timed_out`、`completion_status = SSD_STATUS_TIMEOUT`、完成标志。
   USB 对**未回执**的命令回 `ABORTED COMMAND`（非 FUA 写已提前回执，不再发 host 错误）；
   CLI 打印超时。
2. **延迟释放**：entry / USB 槽 / ring chunk 必须等可释放判据为真才能归还：
   - READ / WRITE：`group_done == true`（FTL 组已回执）；
   - FLUSH：`flush_req` 不再指向该请求（超时路径调用 FLUSH 撤销）；
   - TRIM：`trim_req` 不再指向该请求（超时路径中止 TRIM job 后摘除）。

**迟到完成**不得覆盖 `TIMEOUT` / 完成标志：组完成回调对 `timed_out` 只置 `group_done`；
controller 的 FLUSH / TRIM 完成只摘指针、不写状态。非 FUA 写的迟到失败在 reclaim 时
补记 deferred。

**尽力中止（best-effort abort）**：

- READ / WRITE：FTL 请求中止把该请求的组置为完成、`group_status = TIMEOUT`
  并试触发完成；在飞 NAND 命令完成后组照常回调（HIL 的 `timed_out` 分支只置
  `group_done`），随后即可 reclaim；
- TRIM：controller 超时路径对当前 die 后端调 FTL TRIM 中止，清 job 状态后立即摘
  `trim_req`；
  已提交的 Journal / L2P 命令自然完成；
- FLUSH：FLUSH 撤销。

> [!NOTE]
> 残余：若**单条在飞 NAND / FC 命令永远不完成**，组的在飞计数不归零，slot / entry
> 仍会一直占用。尽力中止不能强制丢弃仍在硬件队列里的命令；这种情况需要控制器复位。

---

<a id="s9" name="s9"></a>
## 9. 设计取舍与主流对照

### 9.1 概念映射

| 主流机制 | NVMe | SATA AHCI | eMMC CMDQ | 本仓 |
|---|---|---|---|---|
| 提交队列 | SQ（多队列） | 命令列表 | Task Descriptor List | 固定 tag 表 |
| 门铃 | SQ tail doorbell | 命令 issue | `CMD44/45` | **无** |
| 命令标识 | command tag | tag | task tag | entry 的 tag（= 数组下标） |
| 完成队列 | CQ | 命令完成 | Task 完成 | 完成标志轮询 |
| 完成通知 | MSI-X 中断 | 中断 | 中断 | **无中断**，主循环轮询 |
| 数据描述符 | PRP / SGL | 数据地址 | 数据地址 | CPU 指针（host 缓冲） |
| 并发度 | 多队列 / 多大 tag | NCQ 深度 | 多 task | mutex 视角：一个前端在飞；槽视角：USB 2 数据 + 1 控制 |
| 超时 / 中止 | abort / timeout | 超时 | — | 请求级 deadline + 尽力中止；无 host 发起的中止命令 |

共同点（本仓已对齐）：设备侧拿到的是**已解析请求**；HIL 只负责排队、执行、回完成；
物理访问与数据搬运归 FTL / FC。

### 9.2 本仓缺什么、为什么现在不补

- **SQ / CQ 环形 + doorbell**：USB BOT 本身串行（CBW → data → CSW），没有第二个
  消费者；host 请求表契约明确要求接 NVMe 时在**本模块**扩展环形队列 / 完成队列，
  不要把 USB 前端的槽状态再复制一份。
- **MSI-X / 中断完成**：本仓完成全部在主循环轮询；数据面本来就是主循环驱动。
- **PRP / SGL**：主机缓冲是指针，没有 IOMMU / 页表；USB 环缓冲已由前端管理。
- **多 outstanding + 仲裁**：只有两个 host 前端、一个 BOT 通道，host mutex 把并发
  收窄到「一个前端在飞」。
- **host 发起的 abort / 强制丢弃**：本仓有请求级 deadline 与尽力中止，但 BOT 没有
  host 可发起的 abort 语义，也不能强制丢弃已进入硬件队列的命令；后一种情形只能靠
  控制器复位（§8.4 残余）。

本仓是 DRAM-less USB SSD controller（有 FTL / L2P / GC），不是无 FTL 的
USB-to-NAND bridge。逐维度的平台差距表见
[`controller_target_features.md`](controller_target_features.md) §6.2。

### 9.3 USB 协议栈选型

**不重写 USB 协议栈**：只写 MSC class 回调与 host request 适配。选 TinyUSB 的关键
理由：MSC 回调在**主循环**执行，避免 FTL 进 ISR。协议栈备选（Cube USBD / CherryUSB）、
许可与 port 细节见 [`controller_target_features.md`](controller_target_features.md)
的 USB 平台与协议栈选型。

### 9.4 接 NVMe 时的扩展点（方向，未实现）

1. host 请求表扩成 SQ / CQ 环形，tag 从固定 `SSD_HOST_ENTRY_NUM` 个扩到设备支持深度；
2. controller 增加 doorbell 处理与 CQ 写入；
3. 完成通道从完成标志轮询改为 CQ 条目 + 中断 / 轮询模式；
4. buffer 从裸指针改为 PRP list / SGL 解析；
5. 前端仲裁从「一个前端在飞」升级为按 tag / 队列的并发调度。

以上是扩展方向，不是当前实现；不要在 USB 前端里预造 NVMe 结构。

---

<a id="s10" name="s10"></a>
## 10. 已知限制

### 10.1 设计限制

- **稀疏拓扑不实现**：要求全部 die 都有 FTL 后端；缺槽直接初始化失败。
- **没有 host 发起的中止**：只有请求级 deadline 与尽力中止；已进入硬件队列的命令
  不能强制丢弃，只能等控制器复位。
- **host 命令串行**：BOT 单命令；设备内部可以并行（两个写 chunk、多个 FTL 子操作）。
- **不支持多 LUN**：单 LUN、固定容量、512 B 块。
- **VWC 掉电窗口**：非 FUA 写提交即回执，回执后数据可能仍在易失缓存 / 未编程；
  掉电会丢。持久性由 FUA / SYNCHRONIZE CACHE 提供，主机不能把普通写回执当作落盘证据。
- **残余超时占用**：单条 NAND / FC 命令永不完成时，slot / entry 会一直占用（§8.4）。

### 10.2 验证与台账入口

- 测试设计、用例矩阵、覆盖缺口：`docs/design/hil_ut_design.md`；
- USB / CLI 上板验证步骤与判据：`docs/guides/usb_msc_verify.md`；
- 风险与未验证缺口：`docs/design/known_open_items.md` 模块 11（HIL）与模块 14（UT）。

---

<a id="app-a" name="app-a"></a>
## 附录 A 常量与阈值

| 常量 | 值 | 语义 |
|---|---|---|
| `FTL_IU_BYTES` | 512 B | 1 LBA = 1 IU；host 与 FTL 的映射单位 |
| `L2P_REGION_SHIFT` | 512 LBA / region | FTL 映射区间；HIL 不依赖该粒度拆请求 |
| `SSD_HOST_ENTRY_NUM` | 4 | 固定 tag 数（3 USB 槽 + 1 CLI pending） |
| `SSD_REQUEST_TIMEOUT_MS` | 5000 ms | 请求级 deadline；超时只解 host 回执 |
| USB 槽数 | 3（2 数据 + 1 控制） | BOT 单命令下的缓冲并发度 |
| chunk 粒度 | 16 KiB | SCSI 数据相按端点缓冲切 chunk；1 chunk = 1 条 host request |
| chunk ring | 2 块 | READ 流式 / WRITE lookahead 的环缓冲 |
| `USB_MSC_UNMAP_MAX` | 16 | 单条 UNMAP 命令可携带的 range 上限 |
