# 存储领域术语表

> 本表是全仓术语的唯一汇总处；设计文档不再各自维护术语表。
> 正文首次出现统一写「专业中文（English）」；缩写保留英文。
> 「禁用 / 机翻」列是翻译与 OCR 的常见污染，`make docs-check` 会拦截。
> 编码命名缩写（`cmd` / `cfg` / `desc` 等）仍留在 `guides/coding_rules.md`，不放本表。

| 专业中文（English） | 缩写 | 类别 | 说明 | 禁用 / 机翻 |
|---|---|---|---|---|
| 主机接口层（Host Interface Layer, HIL） | HIL | 分层 | 主机前端、请求表示、完成闸门 | — |
| 闪存转换层（Flash Translation Layer, FTL） | FTL | 分层 | L2P、GC、WL、Journal、Checkpoint、BBT | — |
| 闪存通道控制器（flash channel controller, FC/FCC） | FC/FCC | 分层 | 本仓用软件复现的硬件控制器 | — |
| 裸片（die） | die | NAND 介质 | 可独立执行命令的 NAND 晶粒 | 模具、死亡、骰子 |
| 平面（plane） | plane | NAND 介质 | 块内可并行编程的平面 | 飞机、层面 |
| 块（block） | block | NAND 介质 | 擦除单位；本器件 64 页/块 | 阻塞、街区 |
| 页（page） | page | NAND 介质 | 读写单位；本器件 4 CW/页 | 页面、呼叫 |
| 通道（channel） | ch | NAND 介质 | 主控到 NAND 的通道 | 频道 |
| 片选（chip enable, CE） | CE | NAND 介质 | 器件级选通信号 | — |
| 逻辑单元（logical unit, LUN） | LUN | NAND 介质 | 器件内独立寻址单元 | — |
| 就绪/忙（Ready/Busy#, R/B#） | R/B# | NAND 介质 | 低 = 忙 | — |
| 码字（codeword, CW） | CW | NAND 介质 | 528 B 编解码单位：META + CRC + USER + ECC parity | 代码字 |
| 元数据（metadata, META） | META | NAND 介质 | 每个 CW 前 4 B，记录本 CW 的扇区 LBA | — |
| 纠错码（error correction code, ECC） | ECC | NAND 介质 | 本仓为软件 BCH | — |
| 开放 NAND 接口（Open NAND Flash Interface, ONFI） | ONFI | NAND 协议 | 命令集与时序标准 | — |
| 独立磁盘冗余阵列（redundant array of independent disks, RAID） | RAID | 可靠性 | 本仓为 CW 间 XOR 条带 | — |
| 编程/擦除次数（Program/Erase cycle, P/E） | P/E | 可靠性 | 块的擦写寿命计数 | — |
| 读干扰（read disturb） | — | 可靠性 | 读操作对相邻页的干扰 | 读扰动 |
| 保持性（retention） | — | 可靠性 | 数据长期保持能力 | 保留、滞留 |
| 原始/不可纠比特错误率（Raw/Uncorrectable Bit Error Rate, RBER/UBER） | RBER/UBER | 可靠性 | 纠错前/后的比特错误率 | — |
| 逻辑块地址（logical block address, LBA） | LBA | 地址 | 主机寻址单位；本仓 1 LBA = 512 B | — |
| 物理块地址（physical block address, PBA） | PBA | 地址 | FTL 内部物理地址；含 cw/plane/die/page/block | — |
| 物理阵列地址（physical array address, PAA） | PAA | 地址 | NAND 命令层芯片内地址；不含 ch/ce | — |
| 逻辑到物理映射（logical-to-physical, L2P） | L2P | 地址 | LBA → PBA 映射表 | — |
| 物理到逻辑映射（physical-to-logical, P2L） | P2L | 地址 | PBA → LBA 反向映射 | — |
| 映射区间（region） | region | 地址 | L2P 分片；本仓 1 region = 512 LBA | 区域、地区 |
| 映射单元（indirection unit, IU） | IU | 地址 | 本仓 IU = 1 CW = 512 B | — |
| 超级块（super block, SB） | SB | 地址 | 跨 plane 的逻辑写入单元 | — |
| 全局块号（gblock） | gblock | 地址 | `plane * BLOCKS_PER_PLANE + block`；BST 唯一索引 | — |
| 地址翻译（address translation） | — | 地址 | LBA → PBA 的映射 | 地址转换 |
| 地址交织（interleaving） | — | 地址 | 地址分散到多个 die/channel 以获得并行 | — |
| 分片（sharding） | — | 地址 | 按固定粒度切分逻辑地址空间 | — |
| 归属（ownership） | — | 地址 | 给定 LBA/region 或物理坐标选出所属实例 | — |
| 后端（back end, BE） | backend/BE | 分层 | 每个 `(ch,ce,lun)` 的执行上下文 | 颈部、后部 |
| 垃圾回收（garbage collection, GC） | GC | FTL | 回收无效页、搬移有效页 | — |
| 磨损均衡（wear leveling, WL） | WL | FTL | 均衡各块擦写次数 | — |
| 写放大（write amplification, WAF/WA） | WAF/WA | FTL | 实际 NAND 写入 / 主机写入 | — |
| 预留空间（over-provisioning, OP） | OP | FTL | 性能与坏块替换预留 | 超额配置 |
| 坏块表（bad block table, BBT） | BBT | FTL | 坏块记录；NAND 上持久化位图 | — |
| 块状态表（block state table, BST） | BST | FTL | 每块状态、温度、有效 CW 数、擦除/读计数 | — |
| 检查点（checkpoint, CP） | CP | FTL | 映射表与状态的周期落盘 | 检查站 |
| 日志（journal） | Journal | FTL | L2P 增量日志；掉电后回放 post-checkpoint 更新 | 期刊 |
| 易失写缓存（volatile write cache, VWC） | VWC | FTL | 写先回执、后落盘的缓存语义 | 挥发性写缓存 |
| 无 DRAM（DRAM-less） | — | FTL | 无外置 DRAM；L2P 全表在 NAND | — |
| 写回（write-back） | — | FTL | L2P cache 延迟写回 | — |
| 先编程后映射（program-before-map） | — | FTL | 先等 NAND 编程成功，再改 L2P/Journal | — |
| 待入账（deferred write completion） | — | FTL | NAND 已编程、L2P/Journal 未入账的子操作 | 延迟写完成 |
| 预测性失效分析（predictive failure analysis, PFA） | PFA | FTL | ECC 趋势/读干扰上升 → 主动搬移并退役 | 预测性故障分析 |
| 读恢复（read recovery） | — | FTL | 读失败后的重读、标坏/搬移 | — |
| 全元数据重建（full metadata rebuild） | — | FTL | 全盘扫描 + 逐 CW 读 META 反查 L2P | — |
| 块元数据快照（per-block metadata snapshot） | — | FTL | 每 gblock 一个 16-bit word，随 CP 落盘 | — |
| 目录检查点（directory checkpoint） | — | FTL | Metadata Directory 的全量快照 | — |
| 空闲池（free pool） | — | FTL | 已擦除、可分配的块池 | — |
| 开放/关闭块（open/closed block） | — | FTL | 正在追加写 / 写满封口等待 GC | — |
| 回收牺牲块（victim block） | victim | FTL | GC 选中的搬移源块 | — |
| L2P 日志区（L2P log area） | — | FTL | L2P region 页的追加日志区 | — |
| 需求分页 FTL（demand-based FTL, DFTL） | DFTL | FTL | 页级映射表按需分页 | — |
| 主机内存缓冲（Host Memory Buffer, HMB） | HMB | FTL | 主机 DRAM 作为设备缓存 | — |
| 分区命名空间（Zoned Namespace, ZNS） | ZNS | 接口 | 按 zone 顺序写的命名空间 | — |
| 灵活数据放置（Flexible Data Placement, FDP） | FDP | 接口 | 主机提示数据放置 | — |
| 开放通道 SSD（Open-Channel SSD, OCSSD） | OCSSD | 接口 | 主机托管 FTL 的 SSD（已被 ZNS 取代） | — |
| 缓存同步（flush） | FLUSH | HIL | 把缓存数据落盘；SCSI SYNCHRONIZE CACHE | 冲洗 |
| 主机请求（host request） | — | HIL | 已解析的主机命令：opcode + LBA + 长度 + 缓冲 | — |
| 主机请求表项（host entry） | — | HIL | 固定 tag 表中的一项，保存一个 host request | — |
| 标签（tag） | tag | HIL | entry 的数组下标，分配时写入 | 吊牌 |
| 主机互斥锁（host mutex） | — | HIL | 同一时刻只允许一个前端向 controller/FTL 提交 | 主机互斥量 |
| 完成标志（complete flag） | — | HIL | 前端轮询的唯一完成判据 | — |
| 完成状态（completion status） | — | HIL | 一次请求最终对主机可见的结果 | — |
| 组状态（group status） | — | HIL | FTL 组完成时写入的状态 | — |
| 可释放（can_release） | — | HIL | FTL/controller 不再引用该请求，entry 可以归还 | — |
| 超时终态（timeout latch） | — | HIL | 超时回执后不接受迟到完成改写状态 | — |
| 会话代次（session generation） | — | HIL | 每次 mount/umount 推进一次，用于判定旧会话 | — |
| 批量传输（Bulk-Only Transport, BOT） | BOT | 主机接口 | CBW → data → CSW 串行 | — |
| 命令块封装（Command Block Wrapper, CBW） | CBW | 主机接口 | BOT 的命令块 | — |
| 命令状态封装（Command Status Wrapper, CSW） | CSW | 主机接口 | BOT 的命令状态块 | — |
| 小型计算机系统接口（Small Computer System Interface, SCSI） | SCSI | 主机接口 | 命令集；本仓用 READ/WRITE/SYNCHRONIZE CACHE/UNMAP | — |
| 解除映射（UNMAP） | UNMAP | 主机接口 | SCSI 逻辑解除映射命令 | 取消映射、去映射 |
| 强制单元访问（Force Unit Access, FUA） | FUA | 主机接口 | 写命令要求落盘后才回执 | — |
| 提交队列/完成队列（Submission/Completion Queue, SQ/CQ） | SQ/CQ | 主机接口 | NVMe 的提交/完成队列 | — |
| 门铃（doorbell） | doorbell | 主机接口 | 主机通知设备取命令的寄存器 | — |
| 描述符（descriptor） | descriptor | 主机接口 | 描述一次命令或数据搬运的结构 | — |
| 物理区域页/分散聚集列表（Physical Region Page / Scatter-Gather List, PRP/SGL） | PRP/SGL | 主机接口 | NVMe 数据缓冲描述方式 | — |
| 消息信号中断（Message Signaled Interrupts, MSI-X） | MSI-X | 主机接口 | NVMe 完成中断机制 | — |
| USB 附加 SCSI（USB Attached SCSI, UAS） | UAS | 主机接口 | 支持命令队列的 USB SCSI 协议 | — |
| 非易失性内存主机控制器接口规范（NVM Express, NVMe） | NVMe | 主机接口 | PCIe 上的命令/队列协议 | — |
| 高级主机控制器接口（Advanced Host Controller Interface, AHCI） | AHCI | 主机接口 | SATA 主机控制器接口 | — |
| 存储控制器（storage controller） | — | 控制器架构 | 管理存储请求的控制器；SSD 控制器是其一种 | — |
| SSD 控制器（SSD controller） | — | 控制器架构 | 主机接口 + FTL + 闪存通道控制 + 缓冲/ECC | — |
| 前端（front end, FE） | FE | 控制器架构 | 面向主机的一侧：接口、命令解析、队列 | — |
| 缓冲管理器（buffer manager） | — | 控制器架构 | 管理数据缓冲与内部总线仲裁 | — |
| 事务调度器（transaction scheduler） | — | 控制器架构 | 决定排队命令何时下发到闪存通道 | — |
| 队列管理器（queue manager） | — | 控制器架构 | 仲裁待处理命令 | — |
| 数据缓存（data cache） | — | 控制器架构 | 主机与 NAND 之间的数据缓冲 | — |
| DMA 引擎（DMA engine） | DMA | 控制器架构 | 主机/闪存通道之间搬运命令与数据 | — |
| ECC 引擎（ECC engine） | — | 控制器架构 | 编解码 ECC 的硬件/软件单元 | — |
| RAID 引擎（RAID engine） | — | 控制器架构 | XOR/RAID 保护计算 | — |
| 固件（firmware） | FW | 控制器架构 | 运行在存储控制器上的软件 | — |
| 多核（multi-core） | — | 控制器架构 | 前端/后端多处理器架构 | — |
| 协处理器（co-processor） | — | 控制器架构 | 卸载 ECC/RAID/加密等计算 | — |
| 主机接口（host interface） | — | 主机接口 | 主机与控制器之间的协议与逻辑 | — |
| 命名空间（namespace） | NS | 主机接口 | NVMe 可格式化为逻辑块的 NVM 容量 | — |
| 命名空间标识（namespace identifier, NSID） | NSID | 主机接口 | 命名空间的 ID | — |
| NVM 子系统（NVM subsystem） | — | 主机接口 | 一个或多个 NVMe 控制器 + 端口 | — |
| 队列对（queue pair） | QP | 主机接口 | 一个提交队列 + 一个完成队列 | — |
| 管理队列（admin queue） | — | 主机接口 | 管理命令的 SQ/CQ（ID 0） | — |
| I/O 队列（I/O queue） | — | 主机接口 | I/O 命令的 SQ/CQ（ID 1..65535） | — |
| 队列深度（queue depth, QD） | QD | 性能 | 同时未完成的命令数 | — |
| 命令描述块（command descriptor block, CDB） | CDB | SCSI | SCSI 命令结构 | — |
| 感知键（sense key） | SK | SCSI | 错误类别 | — |
| 附加感知码（additional sense code, ASC） | ASC | SCSI | 更具体的错误码 | — |
| 附加感知码限定符（additional sense code qualifier, ASCQ） | ASCQ | SCSI | 进一步限定 ASC | — |
| 检查条件（check condition） | — | SCSI | 命令失败的状态 | — |
| 解除映射（TRIM） | TRIM | 主机接口 | SATA 的解除映射命令 | — |
| 丢弃（discard） | — | 主机接口 | Linux block 层解除映射 | — |
| 数据集管理（dataset management, DSM） | DSM | 主机接口 | NVMe 的数据使用提示/解除分配 | — |
| 写零（write zeroes） | — | 主机接口 | NVMe 写零命令 | — |
| 比较（compare） | — | 主机接口 | NVMe 比较命令 | — |
| 校验（verify） | — | 主机接口 | NVMe 校验命令 | — |
| 净化（sanitize） | — | 主机接口 | NVMe 安全擦除命令 | — |
| 安全擦除（secure erase） | — | 主机接口 | 擦除用户数据 | — |
| 格式化 NVM（format NVM） | — | 主机接口 | NVMe 低级格式化 | — |
| 加密擦除（crypto erase） | — | 主机接口 | 删除加密密钥使数据不可读 | — |
| 自监测分析与报告技术（SMART） | SMART | 可靠性 | 健康与寿命日志 | — |
| 串行 ATA（Serial ATA, SATA） | SATA | 接口 | 串行 ATA 接口 | — |
| 串行连接 SCSI（Serial Attached SCSI, SAS） | SAS | 接口 | 企业级串行 SCSI | — |
| 高速外围组件互连（PCI Express, PCIe） | PCIe | 接口 | NVMe 常用底层总线 | — |
| 通用闪存存储（Universal Flash Storage, UFS） | UFS | 接口 | JEDEC 串行闪存协议 | — |
| 嵌入式多媒体卡（embedded MultiMediaCard, eMMC） | eMMC | 接口 | JEDEC 嵌入式闪存协议 | — |
| AT 附件（AT Attachment, ATA） | ATA | 接口 | SATA 的命令集来源 | — |
| 目标（target） | — | 接口 | SCSI/ONFI 中被访问的一方 | — |
| 发起方（initiator） | — | 接口 | SCSI 中发起命令的一方 | — |
| 多平面（multi-plane） | — | NAND 操作 | 跨 plane 并行读/编程/擦除 | — |
| 缓存编程（cache program） | — | NAND 操作 | 页编程与下一页数据重叠 | — |
| 回拷（copy-back） | — | NAND 操作 | 片内搬移页，不经外部缓冲 | — |
| 增强读状态（read status enhanced） | — | NAND 操作 | 查询指定 plane/LUN 的状态 | — |
| 备用区（spare area） | — | NAND 介质 | 页内 ECC/元数据区 | — |
| 带外区（out-of-band, OOB） | OOB | NAND 介质 | 备用区的另一称呼 | — |
| 坏块（bad block） | — | NAND 介质 | 不可用块 | — |
| 出厂坏块（factory bad block） | — | NAND 介质 | 出厂时标记的坏块 | — |
| 增长坏块（grown bad block） | — | NAND 介质 | 使用中新增的坏块 | — |
| 备用块（spare block） | — | NAND 介质 | 用于替换坏块的块 | — |
| 单层单元（single-level cell, SLC） | SLC | NAND 介质 | 1 bit/cell | — |
| 多层单元（multi-level cell, MLC） | MLC | NAND 介质 | 2 bit/cell | — |
| 三层单元（triple-level cell, TLC） | TLC | NAND 介质 | 3 bit/cell | — |
| 四层单元（quad-level cell, QLC） | QLC | NAND 介质 | 4 bit/cell | — |
| 三维 NAND（3D NAND） | — | NAND 介质 | 垂直堆叠的 NAND | — |
| 编程干扰（program disturb） | — | 可靠性 | 编程邻单元导致阈值偏移 | — |
| 耐久性（endurance） | — | 可靠性 | NAND 可承受的 P/E 寿命 | — |
| 读重试（read retry） | — | 可靠性 | 改读参考电压后重读 | — |
| 读阈值（read threshold） | — | 可靠性 | 判定 0/1 的参考电压 | — |
| 硬判决解码（hard-decision decoding） | — | 可靠性 | 单次硬读结果的解码 | — |
| 软判决解码（soft-decision decoding） | — | 可靠性 | 多读 LLR 软信息的解码 | — |
| 低密度奇偶校验码（low-density parity-check, LDPC） | LDPC | 可靠性 | 现代 NAND 常用 ECC | — |
| BCH 码（BCH） | BCH | 可靠性 | 传统硬判决 ECC | — |
| 循环冗余校验（cyclic redundancy check, CRC） | CRC | 可靠性 | 检错码 | — |
| 奇偶校验（parity） | — | 可靠性 | RAID/XOR 冗余 | — |
| 端到端数据保护（end-to-end data protection） | — | 可靠性 | 主机到介质的完整保护链 | — |
| T10 保护信息（T10 protection information, T10 PI） | T10 PI | 可靠性 | SCSI 的 8 B 保护信息 | — |
| 数据完整性字段（data integrity field, DIF） | DIF | 可靠性 | PI 与数据连续存放 | — |
| 数据完整性扩展（data integrity extension, DIX） | DIX | 可靠性 | PI 独立缓冲存放 | — |
| 保护标签（guard tag） | — | 可靠性 | PI 中的 CRC-16 | — |
| 应用标签（application tag） | — | 可靠性 | PI 中的主机自定义字段 | — |
| 参考标签（reference tag） | — | 可靠性 | PI 中通常为 LBA 的字段 | — |
| 页映射（page mapping） | — | FTL 映射 | 每逻辑页一条映射 | — |
| 块映射（block mapping） | — | FTL 映射 | 逻辑块到物理块 | — |
| 混合映射（hybrid mapping） | — | FTL 映射 | 数据块 + 日志块 | — |
| 映射表（mapping table） | — | FTL 映射 | LBA → PBA 表 | — |
| 缓存映射表（cached mapping table, CMT） | CMT | FTL 映射 | SRAM 中的映射缓存 | — |
| 全局转换目录（global translation directory, GTD） | GTD | FTL 映射 | 转换页索引 | — |
| 转换页（translation page） | — | FTL 映射 | 存放映射表的页 | — |
| 日志块（log block） | — | FTL 映射 | 混合映射的更新块 | — |
| 合并（merge） | — | FTL 映射 | 把日志块合入数据块 | — |
| 预写日志（write-ahead log, WAL） | WAL | FTL 一致性 | 先写日志再改映射 | — |
| 有效页计数（valid page count） | — | FTL | 块内有效页数 | — |
| 擦除计数（erase count） | — | FTL | 块擦除次数 | — |
| 每秒输入输出操作数（input/output operations per second, IOPS） | IOPS | 性能 | 随机/顺序 I/O 速率 | — |
| 延迟（latency） | — | 性能 | 请求到响应的耗时 | — |
| 尾延迟（tail latency） | — | 性能 | p99/p999 延迟 | — |
| 吞吐量（throughput） | — | 性能 | 单位时间数据量 | — |
| 服务质量（quality of service, QoS） | QoS | 性能 | 延迟/公平性保证 | — |
| 稳态（steady state） | — | 性能 | SLC 缓存耗尽后的持续性能 | — |
| 写入悬崖（write cliff） | — | 性能 | SLC 缓存耗尽后写速骤降 | — |
| SLC 缓存（SLC cache） | — | 性能 | 部分 TLC/QLC 当 SLC 用 | — |
| 掉电保护（power loss protection, PLP） | PLP | 可靠性 | 电容+逻辑完成在飞写 | — |
| 每日全盘写入次数（drive writes per day, DWPD） | DWPD | 可靠性 | 保修期内每日全盘写入次数 | — |
| 总写入字节数（terabytes written, TBW） | TBW | 可靠性 | 寿命内总写入量 | — |
| 数据路径（data path） | — | 控制器架构 | 数据从主机到 NAND 的搬运路径 | — |
| 控制路径（control path） | — | 控制器架构 | 命令解析、调度、完成回执路径 | — |
| 前端处理器（front-end processor） | — | 控制器架构 | 处理主机命令与队列的处理器 | — |
| 后端处理器（back-end processor） | — | 控制器架构 | 生成 NAND 控制序列的处理器 | — |
| 命令队列（command queue） | — | 主机接口 | 待执行命令的队列 | — |
| 提交队列条目（submission queue entry, SQE） | SQE | 主机接口 | NVMe SQ 中的一个命令条目 | — |
| 完成队列条目（completion queue entry, CQE） | CQE | 主机接口 | NVMe CQ 中的一个完成条目 | — |
| 阶段位（phase bit） | — | 主机接口 | NVMe CQE 的新旧条目标志 | — |
| 乱序执行（out-of-order execution） | — | 调度 | 命令完成顺序可与提交顺序不同 | — |
| 顺序执行（in-order execution） | — | 调度 | 命令按提交顺序完成 | — |
| 队头阻塞（head-of-line blocking） | — | 调度 | 前一条命令阻塞后续命令 | — |
| 仲裁（arbitration） | — | 调度 | 在多个请求间选择下一个执行者 | — |
| 优先级（priority） | — | 调度 | 请求的相对服务等级 | — |
| 写穿（write-through） | — | 缓存 | 写同时落到缓存与介质 | — |
| 读缓存（read cache） | — | 缓存 | 缓存读数据以加速后续读 | — |
| 预取（prefetch） | — | 缓存 | 提前读取可能被访问的数据 | — |
| 健康日志（health log） | — | 可靠性 | 温度/寿命/错误等健康信息 | — |
| 大容量存储类（Mass Storage Class, MSC） | MSC | 主机接口 | USB 大容量存储类 | — |
| 通用串行总线（Universal Serial Bus, USB） | USB | 接口 | 本仓主机接口的物理总线 | — |
| 电容组（capacitor bank） | — | 可靠性 | PLP 用于掉电续命的储能 | — |
| 命名空间管理（namespace management） | — | 主机接口 | NVMe 创建/删除/附加命名空间 | — |
| 管理命令集（admin command set） | — | 主机接口 | NVMe 管理命令集合 | — |
| NVM 命令集（NVM command set） | — | 主机接口 | NVMe 读写等 I/O 命令集合 | — |
| 识别命令（Identify command） | — | 主机接口 | NVMe 查询控制器/命名空间信息 | — |
| 读/写混合（read/write mixing） | — | 调度 | 读写请求交错到达 | — |
| 公平性（fairness） | — | 调度 | 各请求获得服务的均衡程度 | — |
| 重放保护内存块（Replay Protected Memory Block, RPMB） | RPMB | 接口 | eMMC/UFS 的防重放安全分区 | — |
| 启动分区（boot partition） | — | 接口 | eMMC 的硬件启动分区 | — |
| UFS 协议信息单元（UFS Protocol Information Unit, UPIU） | UPIU | 接口 | UFS 的命令/数据/响应封装 | — |
| 任务描述符列表（Task Descriptor List） | — | 接口 | eMMC CMDQ 的命令描述符 | — |
| 任务管理器（task manager） | — | 接口 | UFS 的命令队列控制实体 | — |
| DRAM 控制器（DRAM controller） | — | 控制器架构 | 管理外置 DRAM 的控制器 | — |
| 命令解析器（command parser） | — | 控制器架构 | 解析主机命令 | — |
| 描述符处理器（descriptor processor） | — | 控制器架构 | 解析/生成描述符 | — |
| 中断（interrupt） | — | 控制器架构 | 设备通知主机的事件 | — |
| 轮询（polling） | — | 控制器架构 | 主机/固件主动检查状态 | — |
| 切换模式（Toggle Mode） | — | NAND 协议 | 与 ONFI 并列的 NAND 接口标准 | — |
| 同步 NAND（synchronous NAND） | — | NAND 协议 | 带时钟同步的 NAND 接口 | — |
| 异步 NAND（asynchronous NAND） | — | NAND 协议 | 传统无时钟 NAND 接口 | — |
| 页寄存器（page register） | — | NAND 操作 | 页读写时的片上数据寄存器 | — |
| 缓存寄存器（cache register） | — | NAND 操作 | 支持 cache read/program 的寄存器 | — |
| 坏块管理（bad block management） | — | FTL | 坏块识别、隔离与替换 | — |
| 比特错误率（bit error rate, BER） | BER | 可靠性 | 错误比特占比 | — |
| 异或（XOR） | — | 可靠性 | RAID/奇偶校验的基本运算 | — |
| 扇区（sector） | — | 地址 | 主机侧最小访问单位 | — |
| LBA 格式（LBA format） | — | 地址 | NVMe 的逻辑块大小/元数据格式 | — |
| 精简置备（thin provisioning） | — | 存储管理 | 按需分配物理容量 | — |
| 写缓存（write cache） | — | 缓存 | 写数据的易失缓存 | — |
| 固态硬盘（solid-state drive, SSD） | SSD | 存储设备 | 用 NAND 做持久存储的块设备 | — |
| 闪存（flash memory） | — | NAND 介质 | 非易失半导体存储 | — |
| NAND 闪存（NAND flash） | NAND | NAND 介质 | 按页读写、按块擦除的闪存 | — |
| NOR 闪存（NOR flash） | NOR | NAND 介质 | 支持随机访问的闪存 | — |
| 原子写（atomic write） | — | 一致性 | 写要么完整生效，要么不生效 | — |
| 撕裂写（torn write） | — | 一致性 | 掉电导致一个写只落了一部分 | — |
| 写屏障（write barrier） | — | 一致性 | 保证屏障前的写先落盘 | — |
| 持久性（durability） | — | 一致性 | 数据在掉电后仍可读 | — |
| 崩溃一致性（crash consistency） | — | 一致性 | 掉电后元数据与数据保持一致 | — |
| 巡检读（patrol read） | — | 可靠性 | 后台扫描介质发现弱页/坏块 | — |
| 数据巡检（data scrubbing） | — | 可靠性 | 后台重写/修复弱数据 | — |
| 热节流（thermal throttling） | — | 可靠性 | 温度过高时降速 | — |
| 平均无故障时间（mean time between failures, MTBF） | MTBF | 可靠性 | 可靠性指标 | — |
| 年化故障率（annualized failure rate, AFR） | AFR | 可靠性 | 年故障比例 | — |
| 突发（burst） | — | 性能 | 短时间高速率 | — |
| 持续（sustained） | — | 性能 | 长时间稳定速率 | — |
| 控制器内存缓冲（Controller Memory Buffer, CMB） | CMB | 主机接口 | NVMe 控制器可被主机访问的缓冲 | — |
| 持久内存区（Persistent Memory Region, PMR） | PMR | 主机接口 | NVMe 控制器暴露的持久内存窗口 | — |
| NVMe over Fabrics（NVMe-oF） | NVMe-oF | 主机接口 | 把 NVMe 扩展到网络 fabric | — |
| 自加密硬盘（self-encrypting drive, SED） | SED | 安全 | 盘内自动加密数据 | — |
| 统计组（stats group） | stats group | 统计 | 一个模块/实例的一组统计 | — |
| 名字表（name table） | — | 统计 | 组内字段描述：名字/偏移/宽度/种类 | — |
| 计数器（counter） | counter | 统计 | 单调累计；`stats --clear` 只清这一类 | — |
| 瞬时值（gauge） | gauge | 统计 | 瞬时量（如 `command_used`）；不清零 | — |
| 注册表（registry） | registry | 统计 | 中央注册表：只存 group 描述，不存值 | — |
| 正例/负例（positive/negative test case） | — | 测试 | 正常路径 / 故障或非法输入路径 | — |
| 故障注入（fault injection） | — | 测试 | 主动制造故障 | — |
| 注入点/缝（fault injection point/seam） | seam | 测试 | 代码中允许注入的边界 | — |
| 链接期包装（link-time wrapping） | — | 测试 | 测试构建替换符号，生产源码不动 | — |
| 宏隔离（compile-time isolation） | — | 测试 | 用编译开关整体裁掉测试分支 | — |
| 故障目录（fault catalog） | — | 测试 | 故障分类 + 各层 seam 表 | — |

| L2P 缓存（L2P cache） | — | FTL | 缓存 L2P 映射表的 SRAM/DRAM 结构 | — |
| 归属 die（home die） | — | FTL | 拥有某 region 的 die | — |
| die-major 顺序（die-major order） | — | FTL | 先完成一个 die 的页再下一个 die | — |
| 填充页（dummy page） | — | FTL | cache program 收尾用的不映射零页 | — |
| 检查点纪元（checkpoint epoch） | — | FTL | 设备级两阶段检查点周期 | — |
| 块池账本（block pool ledger） | — | FTL | free/op/spare/closed 四个块池的计数 | — |
| 准入控制（admission control） | — | 调度 | 资源不足时拒绝或延后提交 | — |
| 强制任务（mandatory task） | — | 调度 | 每轮无条件执行、不占配额的任务 | — |
| 任务调用（task invocation） | — | 调度 | 调用一次任务函数，只提交一步 | — |
| 负载档位（load level） | — | 调度 | 按 host 繁忙度选出的 IDLE/NORMAL/BUSY | — |
| 工作量配额（work credit） | — | 调度 | 本轮调度可用的工作量单位 | — |
| 任务表顺序（task table order） | — | 调度 | 后台任务表的位置；等于执行序/优先级 | — |
| 完成标签（completion tag） | — | 调度 | 选择完成服务函数的标签 | — |
| 完成派发表（completion dispatch table） | — | 调度 | command id 到完成上下文的映射表 | — |
| 归属位图（owner bitmap） | — | 调度 | 子操作由哪些完成组贡献的位图 | — |
| 子操作（sub-operation） | — | FTL | 一次提交命令对应的一个 pending 槽 | — |
| 待处理槽（pending slot） | — | FTL | pending 表中的一项 | — |
| 写缓冲（write buffer） | wbuf | FTL | 页打包用的写缓冲 | — |
| 窗口（window） | — | FTL | wbuf/cache 序列的资源提交单位 | — |
| 序列（run） | — | FTL | 跨窗口保持的 cache 读/写序列 | — |
| 待处理表（pending table） | — | FTL | 子操作追踪表 | — |
| 完成组（completion group） | — | FTL | 一条 host 请求的完成单元 | — |
| 写确认（write confirmation） | — | FTL | 写 NAND 成功后把映射更新入账 | — |
| 悬垂映射（dangling mapping） | — | FTL | 映射引用了已回收/无效块 | — |
| 后台调度步（background scheduling step） | — | 调度 | 后台 token bucket 调度的一步 | — |
| 请求槽（request slot） | — | HIL | 固定 tag 表中的一项 | — |
| 提交锁（submission lock） | — | HIL | 同一时刻只允许一个前端提交 | — |
| 可释放条件（release condition） | — | HIL | FTL/controller 不再引用请求 | — |
| 超时状态（timeout state） | — | HIL | 超时回执后不再接受迟到完成 | — |

## 参考来源

- SNIA Dictionary：<https://www.snia.org/education/dictionary/about-dictionary>
- SNIA SSSI Glossary of Terms：<https://www.snia.org/sites/default/files/SSSIGLOSSARYofTerms%20Sept2011.pdf>
- NVM Express Base Specification：<https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4c-2021.06.28-Ratified.pdf>
- ONFI Specification：<https://onfi.org/files/ONFI_5_2_Rev1.0.pdf>
- SCSI (T10) standards：<https://www.t10.org/>
- JEDEC eMMC / UFS：<https://www.jedec.org/>
- SPDK FTL：<https://spdk.io/doc/ftl.html>
- Flash Memory Summit proceedings（LDPC / read retry / NAND reliability）：<https://www.flashmemorysummit.com/>
- NVMe Sanitize / Format NVM 说明：<https://safeguard.sh/resources/blog/nvme-and-ata-sanitize-commands-explained>
- eMMC / UFS 说明：<https://safeguard.sh/resources/blog/emmc-and-ufs-explained-embedded-flash-storage-rpmb-inline-encryption-secure-erase-and-what-phones-store-where>
- T10 DIF / DIX 说明：<https://www.sanblaze.com/post/t10-dif-dix-verification-new-white-paper>
- LDPC / BCH 说明：<https://www.flexxon.com/ecc-in-flash-storage/>