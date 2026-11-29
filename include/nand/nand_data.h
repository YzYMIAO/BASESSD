#ifndef NAND_DATA_H
#define NAND_DATA_H

#include "nand_config.h"
#include "nand_protocol.h"
#include "ssd_types.h"

#include <stdint.h>

/*
 * NAND 数据阶段接口（PIO / DMA 共用）。
 *
 * 一次 xfer 由若干 segment 组成：
 *   - 随机 CW：1 段 528 B；
 *   - 满页 4 CW：1 段 2112 B（连续）或 4 段 528 B（不连续）；
 *   - 双 plane：按连续性拆段。
 *
 * PIO 与 MDMA 都实现同一 nand_data_ops_s；UOP 引擎只调用 start/poll/abort。
 * PIO 在 start 内同步完成，poll 恒 OK；MDMA 在 start 内只启动传输，poll 返回
 * NOT_READY / OK / ERROR / TIMEOUT。
 *
 * 详见 .claude/review/DMA_MEM2MEM_DISCUSSION.md §9。
 */

#define NAND_DATA_SEG_MAX          (CW_TOTAL_MAX) /* 单次 xfer 最多覆盖全部 CW（含双 plane） */
#define NAND_DATA_SEG_COUNT_SINGLE (1U)
#define NAND_DATA_DIR_COUNT        (2U) /* FMC_TO_MEM / MEM_TO_FMC */
#define NAND_DATA_TIMEOUT_MS       (100U)

typedef enum NAND_DATA_DIR_E
{
    NAND_DATA_DIR_FMC_TO_MEM = 0, /* 读：FMC 数据窗口 → buffer */
    NAND_DATA_DIR_MEM_TO_FMC = 1, /* 写：buffer → FMC 数据窗口 */
} nand_data_dir_e;

typedef struct NAND_DATA_SEG_S
{
    BYTE *buf; /* 非缓存段；segment 之间的顺序即页内顺序 */
    DWORD len; /* 528 / 2112 / 4224 */
} nand_data_seg_s;

typedef struct NAND_DATA_XFER_S
{
    nand_data_dir_e dir;
    volatile BYTE  *fmc_data; /* FMC 数据窗口（固定地址） */
    nand_data_seg_s seg[NAND_DATA_SEG_MAX];
    BYTE            seg_count;
    DWORD           total_len; /* = 各 segment len 之和；backend 断言 */
    DWORD           timeout_ms;
    DWORD           wait_start_ms; /* 首次等待总线/通道资源的毫秒时间戳 */
    BYTE            started;       /* 调用方维护：1 = 已 start、等待 poll */
    BYTE            waiting;       /* 1 = 正在等待资源，尚未 start */
} nand_data_xfer_s;

/* 后端实例：ctx 由 target 绑定（MDMA 用；小传输 PIO 忽略）。
 * start：OK = 已启动；NOT_READY = 资源忙，稍后重试；其他 = 失败。
 * poll：OK = 完成；NOT_READY = 在飞；TIMEOUT / OPERATION_FAILED = 失败。
 * abort：幂等；停止在飞传输并释放后端资源。 */
typedef struct NAND_DATA_OPS_S
{
    nand_result_e (*start)(void *ctx, nand_data_xfer_s *xfer);
    nand_result_e (*poll)(void *ctx, nand_data_xfer_s *xfer);
    void (*abort)(void *ctx, nand_data_xfer_s *xfer);
} nand_data_ops_s;

/* 后端实例：PIO 同步完成；MDMA 在 start 内只启动传输，poll 返回 NOT_READY / OK / ERROR。 */
extern const nand_data_ops_s g_nand_data_ops_pio;
extern const nand_data_ops_s g_nand_data_ops_mdma;

#endif /* NAND_DATA_H */
