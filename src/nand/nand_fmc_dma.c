/*
 * nand_fmc_dma.c — FMC NAND 数据阶段 MDMA 后端
 *
 * 与 PIO 后端同级。start() 从平台 MDMA 通道池申请通道，启动第一个 segment
 * 后立即返回；完成由中断推进，poll() 返回 NOT_READY / OK / ERROR / TIMEOUT，
 * 终态归还通道。多 segment 在 poll 内复用同一通道串行启动。
 *
 * 每个 (ch, ce) 一个上下文；通道不按 target 静态分配，所有 target 共享 16
 * 条通道的全局池。
 *
 * FMC 数据窗口固定；segment 连续时由调用方合并成一条（满页 2112 B），
 * 随机 CW 则是一条 528 B。Buffer/窗口均为非缓存段，本后端不做 cache 维护。
 *
 * implements nand_data.h（MDMA 数据阶段后端）。
 */

#include "nand_fmc_dma.h"

#include "assertion.h"
#include "dma.h"
#include "nand_data.h"
#include "platform.h" /* platform_now_ms */

typedef struct NAND_FMC_DMA_CTX_S
{
    nand_data_xfer_s *xfer[NAND_DATA_DIR_COUNT]; /* 每方向在飞 xfer；NULL = 空闲 */
    BYTE              ch[NAND_DATA_DIR_COUNT];   /* 申请到的池通道；NONE = 空闲 */
    DWORD             start_ms[NAND_DATA_DIR_COUNT];
} nand_fmc_dma_ctx_s;

static nand_fmc_dma_ctx_s s_nand_dma_ctx[CH_NUM][CE_NUM];

static nand_fmc_dma_ctx_s *nand_fmc_dma_ctx_cast(void *ctx)
{
    ASSERT(ctx != NULL);
    return (nand_fmc_dma_ctx_s *)ctx;
}

static void nand_fmc_dma_release(nand_fmc_dma_ctx_s *ctx, nand_data_dir_e dir)
{
    const BYTE di = (BYTE)dir;

    dma_nand_abort(ctx->ch[di]);
    dma_nand_channel_free(ctx->ch[di]);
    ctx->ch[di]       = DMA_NAND_CHANNEL_NONE;
    ctx->xfer[di]     = NULL;
    ctx->start_ms[di] = 0U;
}

static nand_result_e nand_fmc_dma_start(void *ctx_ptr, nand_data_xfer_s *xfer)
{
    nand_fmc_dma_ctx_s *ctx = nand_fmc_dma_ctx_cast(ctx_ptr);

    ASSERT(xfer != NULL);
    ASSERT(xfer->fmc_data != NULL);
    ASSERT((xfer->seg_count > 0U) && (xfer->seg_count <= NAND_DATA_SEG_MAX));
    ASSERT((DWORD)xfer->dir < NAND_DATA_DIR_COUNT);

    const BYTE di    = (BYTE)xfer->dir;
    DWORD      total = 0U;

    for (BYTE s = 0U; s < xfer->seg_count; s++)
    {
        ASSERT(xfer->seg[s].buf != NULL);
        total += xfer->seg[s].len;
    }
    ASSERT(total == xfer->total_len);

    if (ctx->xfer[di] != NULL)
    {
        return NAND_RESULT_NOT_READY; /* 本 target 同方向已有在飞事务 */
    }

    BYTE       ch     = DMA_NAND_CHANNEL_NONE;
    const BOOL to_mem = (xfer->dir == NAND_DATA_DIR_FMC_TO_MEM) ? true : false;

    if (dma_nand_channel_alloc(to_mem, &ch) == false)
    {
        return NAND_RESULT_NOT_READY; /* 池空：让出重试 */
    }

    ctx->xfer[di]     = xfer;
    ctx->ch[di]       = ch;
    ctx->start_ms[di] = platform_now_ms();

    dma_nand_seg_s segs[NAND_DATA_SEG_MAX];

    for (BYTE s = 0U; s < xfer->seg_count; s++)
    {
        segs[s].buf = xfer->seg[s].buf;
        segs[s].len = xfer->seg[s].len;
    }

    const func_status_e dma_st = dma_nand_start(ch, to_mem, segs, xfer->seg_count);
    const nand_result_e st     = (dma_st == FUNC_STATUS_SUCCESS) ? NAND_RESULT_OK : NAND_RESULT_OPERATION_FAILED;

    if (st != NAND_RESULT_OK)
    {
        nand_fmc_dma_release(ctx, xfer->dir);
    }
    return st;
}

static nand_result_e nand_fmc_dma_poll(void *ctx_ptr, nand_data_xfer_s *xfer)
{
    nand_fmc_dma_ctx_s *ctx = nand_fmc_dma_ctx_cast(ctx_ptr);

    ASSERT(xfer != NULL);
    ASSERT((DWORD)xfer->dir < NAND_DATA_DIR_COUNT);

    const BYTE di = (BYTE)xfer->dir;

    if (ctx->xfer[di] != xfer)
    {
        return NAND_RESULT_OPERATION_FAILED;
    }

    switch (dma_nand_state(ctx->ch[di]))
    {
        case DMA_NAND_STATE_DONE:
            nand_fmc_dma_release(ctx, xfer->dir);
            return NAND_RESULT_OK;

        case DMA_NAND_STATE_BUSY:
            if ((platform_now_ms() - ctx->start_ms[di]) >= xfer->timeout_ms)
            {
                nand_fmc_dma_release(ctx, xfer->dir);
                return NAND_RESULT_TIMEOUT;
            }
            return NAND_RESULT_NOT_READY;

        case DMA_NAND_STATE_ERROR:
        case DMA_NAND_STATE_IDLE:
        default:
            nand_fmc_dma_release(ctx, xfer->dir);
            return NAND_RESULT_OPERATION_FAILED;
    }
}

static void nand_fmc_dma_abort(void *ctx_ptr, nand_data_xfer_s *xfer)
{
    nand_fmc_dma_ctx_s *ctx = nand_fmc_dma_ctx_cast(ctx_ptr);

    ASSERT(xfer != NULL);
    ASSERT((DWORD)xfer->dir < NAND_DATA_DIR_COUNT);

    const BYTE di = (BYTE)xfer->dir;

    if (ctx->xfer[di] == xfer)
    {
        nand_fmc_dma_release(ctx, xfer->dir);
    }
}

void *nand_fmc_dma_ctx_get(BYTE ch, BYTE ce)
{
    ASSERT((ch < CH_NUM) && (ce < CE_NUM));
    return &s_nand_dma_ctx[ch][ce];
}

const nand_data_ops_s g_nand_data_ops_mdma = {
    .start = nand_fmc_dma_start,
    .poll  = nand_fmc_dma_poll,
    .abort = nand_fmc_dma_abort,
};
