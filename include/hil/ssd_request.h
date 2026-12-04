#ifndef SSD_REQUEST_H
#define SSD_REQUEST_H

/*
 * ssd_request.h — HIL 主机请求表示与完成闸门。
 *
 * 定义 ssd_req_s（两种 host 前端共用的请求对象）与其生命周期契约：一条 host
 * 请求对应 FTL 的一个完成组，HIL 不再按 LUN 切子请求；plane 配对 / die-major
 * 下发由 FTL 决定。completion_status 只由 HIL 写（见下方字段说明）。
 */

#include "ftl_type.h" /* ftl_io_req_s */
#include "ssd_types.h"
#include "stats.h" /* SSD_STATS_ENABLE（统计专用声明/调用按档裁剪） */
#include "timer.h" /* timer_deadline_s / timer_time_due */

#include <stddef.h>

/* HIL controller 的前向 typedef（host_io.h 等模块头使用）。 */
typedef struct SSD_CONTROLLER_S ssd_ctl_s;

/* 命令执行 deadline：controller submit → FTL 组完成。
 * 必须大于最坏正常路径（GC + NAND 超时）；超时只表示「不再等主机回执」，
 * 不代表 FTL 在飞资源已释放（见 timed_out 的生命周期契约）。
 * USB 前端另有槽级 host 命令 deadline（命令到达 → 回执），覆盖排队与多 range
 * UNMAP；两者不是同一语义，不共用起点。 */
#define SSD_REQUEST_TIMEOUT_MS (5000U)

/* HIL 主机请求类型（与 SCSI / CLI 命令解耦的内部表示）。 */
typedef enum SSD_REQUEST_OPCODE_E
{
    SSD_REQUEST_READ = 0, /* 读：buffer 是回填目标 */
    SSD_REQUEST_WRITE,    /* 写：buffer 是数据源 */
    SSD_REQUEST_FLUSH,    /* SYNCHRONIZE CACHE / CLI fl */
    SSD_REQUEST_TRIM      /* SCSI UNMAP / CLI tr（逻辑解除映射） */
} ssd_req_opcode_e;

/*
 * HIL 主机请求。
 *
 * 生命周期：由 host 请求表 entry 持有（USB/CLI）。complete_flag 置 1 只表示
 * host 侧可回执；若 timed_out，entry 还必须等
 * ssd_controller_request_can_release() 为真（FTL/controller 不再引用）才能归还。
 * READ/WRITE 由设备级 FTL 一次受理；completion_status 是组完成回执。
 *
 * ⚠ completion_status 是 **host 可见**状态，只允许 HIL 写：
 *   - submit 初始化；
 *   - ssd_request_mark_timeout 写 TIMEOUT（超时终态）；
 *   - ssd_request_group_complete 在 FTL 组完成且未超时时写 completion_status。
 * FTL 组完成写的是 `group_status`，回调后才转 completion_status——
 * 否则迟到完成会把 TIMEOUT 覆盖成 OK。
 */
typedef struct SSD_REQUEST_S
{
    ssd_req_opcode_e opcode;            /* 请求类型 */
    DWORD            start_lba;         /* 起始 host 全局 LBA（DWORD；512 B IU ⇒ 2 TiB） */
    DWORD            block_count;       /* 连续 LBA 数（IU 数，不是页数） */
    void            *buffer;            /* READ 回填 / WRITE 数据源 */
    size_t           buffer_size;       /* buffer 容量（controller 入口校验） */
    ssd_status_e     completion_status; /* host 可见完成状态（只由 HIL 写） */
    ssd_status_e     group_status;      /* FTL 组完成写入的状态（回调后转 completion_status） */
    BOOL             complete_flag;     /* true = 本请求已完成（USB/CLI 轮询） */
    BOOL             group_done;        /* FTL 组已回执（超时后 can_release 用） */
    timer_deadline_s deadline;          /* 命令执行 deadline（controller submit 时 arm；前端只读） */
    BOOL             timed_out;         /* HIL 已放弃 host 回执；迟到完成不得改状态 */
#if SSD_STATS_ENABLE
    DWORD start_us;    /* 提交时刻（µs，命令延迟直方图） */
    BOOL  start_timed; /* true = start_us 有效 */
#endif
    ftl_io_req_s io; /* FTL 组提交模板（设备级一条请求对应一个组） */
    /* 读页就绪（可选，USB 流式读）：FTL 逐 子操作 回调；ctx 由前端给。 */
    void (*on_page_ready)(void *ctx, DWORD lba, DWORD count);
    void *on_page_ready_ctx;
} ssd_req_s;

/*
 * 请求生命周期不变量（HIL 唯一写者；前端只读）：
 *   1. complete_flag == true ⇒ completion_status 已是终态，且**先写状态后置标志**；
 *   2. group_status 只由 FTL 组回调写；completion_status 只由 HIL 写；
 *   3. timed_out == true ⇒ completion_status == TIMEOUT；此后迟到的组完成只置
 *      group_done，不得改写 completion_status；
 *   4. READ/WRITE 的 entry 可释放 ⇔ group_done == true；
 *      FLUSH/TRIM 可释放 ⇔ controller 已摘掉对应在飞指针；
 *   5. complete_flag 不表示 FTL/controller 已释放引用；前端必须按第 4 条回收；
 *   6. deadline 只在 controller submit 时 arm；前端只读，超时判定用
 *      timer_deadline_expired()，不得用 0 当「未提交」哨兵。
 */

/** @brief 复位 host 失败回执的日志限流（controller init 调用一次；统计关闭也保留）。 */
void ssd_request_log_init(void);

#if SSD_STATS_ENABLE
/**
 * @brief HIL 请求统计注册（controller init 调用一次；幂等，重入会重置计数）
 */
void ssd_request_stats_register(void);

/**
 * @brief 已受理的主机命令计数
 *
 * @param opcode 请求类型（READ / WRITE / FLUSH / TRIM）
 */
void ssd_request_note_cmd(ssd_req_opcode_e opcode);

/** @brief host 超时回执计数（ssd_request_mark_timeout 调用） */
void ssd_request_note_timeout(void);

/** @brief 异步完成回执为失败（非 OK、非 TIMEOUT）的计数 */
void ssd_request_note_bad_status(void);

/**
 * @brief 记录一次请求的完成延迟（只记一次）
 *
 * @param request 请求（start_timed 为 false 时直接返回）
 */
void ssd_request_note_latency(ssd_req_s *request);

/**
 * @brief 记录一次读页就绪延迟（submit → 该 子操作 数据就位）
 *
 * @param request 请求（start_timed 为 false 时直接返回）
 * @param us      延迟（µs）
 */
void ssd_request_note_page_latency(const ssd_req_s *request, DWORD us);
#endif

/**
 * @brief 标记 host 侧超时（只改可见状态；FTL 在飞资源由 can_release 判定）
 *
 * 幂等：已标记过的请求直接返回——USB 前端在 `timed_out && !ack_sent` 时
 * 会再次调用本函数补发回执，重复标记不得重复计数或改状态。
 *
 * @param request 请求（非空）
 */
void ssd_request_mark_timeout(ssd_req_s *request);

/**
 * @brief 同步完成一个请求：先写 host 可见状态，再置完成标志（I3）。
 *
 * @param request 请求（非空）
 * @param status  host 可见状态
 */
void ssd_request_complete_now(ssd_req_s *request, ssd_status_e status);

/**
 * @brief FTL 完成组回调：写回聚合状态/完成标志。
 *
 * @note ctx 必须是 ssd_req_s；一条 host 请求对应一个 FTL 组。
 */
void ssd_request_group_complete(void *ctx);

#endif /* SSD_REQUEST_H */
