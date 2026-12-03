#ifndef FTL_INTERFACE_H
#define FTL_INTERFACE_H

/*
 * ftl_interface.h — FTL 公共 host / 启动契约（API v1）
 *
 * 本头暴露 HIL / boot 使用的主机路径与设备 / LUN 后端初始化 API；
 * FTL 模块内部头在 src/ftl/，调用者不需要知道任何 workspace 类型。
 *
 * 调用上下文：
 *   - ftl_service_pump(): 主循环每轮一次，设备级；
 *   - ftl_service():      主循环每轮对每个 die 后端调用；
 *   - submit/flush/trim:  HIL 控制路径，异步推进，不得在回调中自旋。
 */

#include "ftl_geometry.h" /* 公共几何 / 拓扑契约（不含 FC 头） */
#include "ftl_type.h"     /* ftl_ctx_s / ftl_io_req_s / ftl_status_e */
#include "ssd_types.h"
#include "stats.h" /* SSD_STATS_ENABLE（统计专用声明按档裁剪） */

#define FTL_API_VERSION (1U)

/* ── 启动 / 恢复 ── */

typedef enum FTL_BOOT_TYPE_E
{
    FTL_BOOT_FRESH_START = 0,
    FTL_BOOT_CLEAN_START,
    FTL_BOOT_POWER_FAILURE,
} ftl_boot_type_e;

typedef struct FTL_BOOT_REPORT_S
{
    ftl_boot_type_e boot_type;       /* Fresh / clean / power-failure */
    DWORD           cp_sequence;     /* Checkpoint sequence（0 = 无） */
    DWORD           journal_entries; /* 回放的 Journal entry 数 */
    BOOL            blocks_restored; /* true = 块元数据快照已加载 */
    BOOL            scoped;          /* true = 范围化恢复（部分旧映射丢失） */
} ftl_boot_report_s;

/* ── 查询 / 谓词 / getter ── */

/**
 * @brief 取紧凑 die 号对应的 LUN 后端（不透明句柄）
 *
 * @param die 紧凑 die 号（< DIE_MAX；未分配的尾项不得访问）
 * @return 后端指针（非空）
 */
ftl_ctx_s *ftl_ctx_get(BYTE die);

/**
 * @brief 取 LBA 所属 L2P region 的 owner die（元数据落点，不是 data die）。
 *
 * @param lba 全局 LBA
 * @return owner die（数据 PBA 的 die 来自 L2P 条目，可能不同）
 */
BYTE ftl_lba_region_owner_die(DWORD lba);

/**
 * @brief 校验 LUN 后端归属与紧凑 die 表的往返一致性
 *
 * @return true = 一致；false = 归属/拓扑公式漂移
 */
BOOL ftl_route_verify(void);

/**
 * @brief 计算主机可见的 LBA 上限（开机一次）
 *
 * 按实际坏块集，取各 LUN 后端/plane 的最小可用块数；runtime 新增坏块不缩容。
 *
 * @return 主机 LBA 上限（>= 1）
 */
DWORD ftl_host_lba_max(void);

/**
 * @brief 计算当前介质布局版本（拓扑指纹）
 *
 * 数据通路用**全局 LBA**（页 META / journal 存 host 全局 LBA）：
 * - DIE_MAX == 1：global == local，介质上的值逐位不变 ⇒ 版本保持 BASE，
 *   **不额外格式化**（与现有单 die 介质兼容）。
 * - DIE_MAX > 1：把 die 数 + topology map 哈希编入版本 ⇒ 不同拓扑（哪怕 die 数
 *   相同）也会被识别为版本不符，首次启用自动全片格式化。
 * 这是本仓自定的格式策略。
 *
 * @return 介质布局版本
 */
DWORD ftl_media_layout_version(void);

/**
 * @brief 取后端拓扑（只读）
 *
 * @param ftl LUN 后端（非 NULL）
 * @return 后端内嵌的 ch/ce/lun 拓扑（随LUN 后端生命周期有效）
 */
const ftl_topo_s *ftl_topo_get(const ftl_ctx_s *ftl);

#if SSD_STATS_ENABLE
/**
 * @brief 完成派发侧的进展签名（主循环空转判据）。
 *
 * = 已消费完成数 + 成功下发的 host 子操作数。只用于比较两次采样是否变化；
 * u32 回绕不影响相等比较。
 *
 * @return 进展签名
 */
DWORD ftl_op_stats_progress(void);
#endif

/**
 * @brief host 写启动许可（读不经过本判据）
 *
 * HIL 在提交 WRITE 前调用；false 时应保持 HIL 请求未提交并稍后重试，
 * 而不是把它当作永久失败。
 *
 * @param ftl LUN 后端
 * @return true 允许启动；false 当前应暂缓 host 写
 */
BOOL ftl_host_write_is_admitted(const ftl_ctx_s *ftl);

/**
 * @brief 取走并清除 volatile write cache 的 deferred error 标志。
 * @param ftl FTL 上下文
 * @return true = 上一次已回执的写后来失败，下一条 host 命令应上报错误
 */
BOOL ftl_take_deferred_error(ftl_ctx_s *ftl);

/* ── 拓扑 / 启动 / 恢复 ── */

/**
 * @brief 由上电扫描结果构建紧凑 die 表（纯 RAM，不碰硬件）
 *
 * 只给实际存在且探测有响应的 LUN 分配紧凑 die 号。
 *
 * @param targets 板级物理拓扑（CH_NUM × CE_NUM；armed 之前已填）
 * @return true = 至少一个 die 且往返自检通过；false = 无 die / 越界 / 自检失败
 */
BOOL ftl_topology_build(const nand_target_info_s targets[CH_NUM][CE_NUM]);

/**
 * @brief 判定介质是否需要格式化。
 * @param ftl FTL 上下文
 * @param need_format 输出：true = 需要格式化
 * @return FTL_OK 判定完成；FTL_ERROR CP 介质读不通（调用者不得擦片）
 */
ftl_status_e ftl_boot_check_format(ftl_ctx_s *ftl, BOOL *need_format);

/**
 * @brief 全量格式化当前 LUN 后端的介质。
 * @param ftl FTL 上下文
 * @param verify true = 逐块擦除体检
 * @return FTL_OK 成功；FTL_ERROR 失败
 */
ftl_status_e ftl_boot_format(ftl_ctx_s *ftl, BOOL verify);

/**
 * @brief 执行启动恢复并输出启动类型/Checkpoint/Journal 统计。
 * @param ftl FTL 上下文
 * @param report 启动报告；可为 NULL
 * @return FTL_OK 成功；FTL_ERROR 恢复失败
 */
ftl_status_e ftl_boot_recover(ftl_ctx_s *ftl, ftl_boot_report_s *report);

/**
 * @brief 打印本 LUN 后端的池占用（boot 基线）
 *
 * @param ftl 已初始化的 LUN 后端（只读）
 */
void ftl_boot_print_usage(const ftl_ctx_s *ftl);

/**
 * @brief 打印固定分区与数据区的坏块分布（开机基线）。
 * @param ftl FTL 上下文（只读）
 */
void ftl_boot_print_bad_areas(const ftl_ctx_s *ftl);

/* ── 控制 / 中止 ── */

/**
 * @brief 撤销LUN 后端归属（boot 失败回退 fc_service 时用）
 *
 * @note 清空 op 归属表后，ftl_op_route_get 返回 NULL；ftl_ctx_get 不依赖该表。
 */
void ftl_route_clear(void);

/**
 * @brief 中止属于同一 host 请求的所有 FTL 组
 *
 * 停止下发剩余子操作；在飞 NAND 命令按自身超时完成，组完成时仍通知请求
 * （HIL 的 timed_out 回调只递减在飞计数）。不会强制丢弃仍在 FC/NAND 里的命令。
 *
 * @param ctx HIL 请求指针（非空；即各 run 的 on_complete_ctx）
 */
void ftl_abort_request(void *ctx);

/**
 * @brief 中止本 LUN 后端的 TRIM job
 *
 * 只清 job 状态，已提交的 Journal/L2P 命令自然完成；不触碰 HIL 请求。
 *
 * @param ftl LUN 后端
 */
void ftl_trim_abort(ftl_ctx_s *ftl);

/**
 * @brief 放弃当前 FLUSH job（host 复位等撤销路径）。
 * @param ftl FTL 上下文
 */
void ftl_flush_abort(ftl_ctx_s *ftl);

/* ── Host I/O ── */

/**
 * @brief 设备级非阻塞提交读请求（唯一 host 读提交入口）。
 *
 * 请求按**全局 LBA** 描述，die 由 FTL 内部解析；调用者不选实例。
 * scheduler item 归属首 LBA 的 region owner die（`ftl_lba_region_owner_die`）；
 * data die 由 L2P 条目的 PBA 给出。组本身是设备级的（`ftl_dev_s.pending`），
 * 跨 die 由 drain 逐段解析。
 *
 * @param req IO 请求描述（lba/buffer/count/完成通知）
 * @return FTL_OK 已受理
 *         FTL_AGAIN 组槽不足（瞬态背压，调用者稍后重试）
 *         FTL_ERROR 参数非法 / LBA 越界 / 延迟写错误
 */
ftl_status_e ftl_submit_read(const ftl_io_req_s *req);

/**
 * @brief 设备级非阻塞提交写请求（唯一 host 写提交入口）。
 *
 * 同 ftl_submit_read；额外可能因 host 写 admission 暂缓返回 FTL_AGAIN。
 *
 * @param req IO 请求描述（同 ftl_submit_read）
 * @return FTL_OK 已受理
 *         FTL_AGAIN host 写 admission 暂缓 / 组槽不足（调用者稍后重试）
 *         FTL_ERROR 参数非法 / LBA 越界 / 延迟写错误
 */
ftl_status_e ftl_submit_write(const ftl_io_req_s *req);

/* ── 周期任务 ── */

/**
 * @brief 注册 FTL 的周期任务（统计日志 / 后台节拍 / GC-WL 求值）
 *
 * 必须在全部LUN 后端 boot 成功之后调用一次；失败回退 fc_service 时不调用。
 * 周期与内部策略由 FTL 决定，调用者不需要知道。
 * 重复调用会被拒绝（debug ASSERT；release 记日志后返回，不重复注册）。
 */
void ftl_timer_tasks_start(void);

/* ── 入口 ── */

/**
 * @brief 复位 FTL 文件级全局静态（所有 LUN 后端 init 之前调用一次）
 *
 * 这些静态落在 NOLOAD 段，上电/软复位都不清零；必须在 ftl_device_init 之前
 * 调用，否则 boot once 守卫可能被随机残留误判为「已初始化」。
 *
 * @note 只复位文件级静态；后端内状态由 ftl_ctx_init 负责。
 */
void ftl_global_init(void);

/**
 * @brief 设备级一次初始化：全局完成表 + LUN 后端归属 + 每 (ch,ce) 共享 L2P cache
 *
 * 调用顺序：ftl_topology_build → ftl_global_init → 本函数 → 逐 LUN 后端 init。
 * 重复调用会被拒绝（debug ASSERT；release 记日志后返回，不重复清 cache）。
 *
 * @note 设备级只调一次；每个 LUN 后端的 workspace 与模块状态由 ftl_ctx_init 装配。
 */
void ftl_device_init(void);

/**
 * @brief 初始化一个 LUN 后端的 workspace 与模块状态
 *
 * 必须在 ftl_device_init 之后、逐 LUN 后端推进；LUN 后端的 workspace 由 FTL 自持。
 * 每个 die 只能成功初始化一次；重复调用返回 FTL_ERROR（release 也拒绝）。
 *
 * @param die 紧凑 die 号（< DIE_MAX = 运行时实际 die 数）
 * @return FTL_OK 成功；FTL_ERROR 重复初始化 / 本 target 无 L2P cache /
 *         元数据候选池构建失败
 */
ftl_status_e ftl_ctx_init(BYTE die);

/**
 * @brief 开始异步 FLUSH job（幂等）。
 * @param ftl FTL 上下文
 */
void ftl_flush_begin(ftl_ctx_s *ftl);

/**
 * @brief 推进 FLUSH job。
 * @param ftl FTL 上下文
 * @return true 完成；false 下一轮继续
 */
BOOL ftl_flush_step(ftl_ctx_s *ftl);

/**
 * @brief 登记 [lba, lba+count) 的异步 TRIM。
 * @param ftl FTL 上下文
 * @param lba 起始逻辑地址
 * @param count 连续 LBA 数（>0）
 * @return FTL_OK 已登记；FTL_AGAIN 已有 TRIM 在飞；FTL_ERROR 参数非法
 */
ftl_status_e ftl_trim_begin(ftl_ctx_s *ftl, DWORD lba, DWORD count);

/**
 * @brief 推进 TRIM job。
 * @param ftl FTL 上下文
 * @return FTL_OK 完成；FTL_AGAIN 仍有剩余；FTL_ERROR 中止
 */
ftl_status_e ftl_trim_step(ftl_ctx_s *ftl);

/**
 * @brief 设备级每轮泵（完成派发 + cache 拷贝 + 全局调度）
 *
 * @note 必须先于所有 ftl_service()，且每轮只调一次。
 */
void ftl_service_pump(void);

/**
 * @brief 单个 die 后端的服务；多 die 下每个后端都要调用。
 * @param ftl FTL 上下文（非 NULL）
 */
void ftl_service(ftl_ctx_s *ftl);

/** @brief 全局 host 阶段派发（所有 die READ → WRITE → 后台 job）。 */
void ftl_service_dispatch_all(void);

/**
 * @brief 恢复第一阶段：扫 CP / 加载块表，不 replay Journal。
 */
ftl_status_e ftl_boot_prepare(ftl_ctx_s *ftl);

/**
 * @brief 恢复第一阶段（扫描）：只扫 CP / Journal 并判型，不加载块表。
 */
ftl_status_e ftl_boot_prepare_scan(ftl_ctx_s *ftl);

/** @brief 恢复第一阶段（加载）：按扫描结果加载块元数据快照。 */
ftl_status_e ftl_boot_prepare_load(ftl_ctx_s *ftl);

/**
 * @brief 设备级 CP barrier 共识（全部 die scan 之后、load 之前调用）。
 *
 * @return true = 共识成立且各 die 已回滚；false = 无法达成（拒绝启动）
 */
BOOL ftl_boot_barrier_consensus(void);

/**
 * @brief 恢复第二阶段：replay Journal / 建池 / 输出启动报告。
 */
ftl_status_e ftl_boot_replay(ftl_ctx_s *ftl, ftl_boot_report_s *report);

#endif /* FTL_INTERFACE_H */
