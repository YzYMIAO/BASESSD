/*
 * nand_fmc_pio.c — FMC NAND 数据阶段 PIO 后端
 *
 * 与 MDMA 后端同级：nand_fmc.c 只把 nand_data_xfer_s 交给 backend，
 * 本文件按 segment 逐字节读写 FMC 数据窗口。
 *
 * 写方向每字节后 __DMB()：volatile 不保证连续写 FMC 数据寄存器的顺序（H16）。
 * 读方向不需要额外屏障；DMA 后端在完成后负责同步。
 *
 * implements nand_data.h（PIO 数据阶段后端）。
 */

#include "assertion.h"
#include "nand_data.h"
#include "nand_fmc.h" /* sys_port.h（__DMB） */
#include "ssd_types.h"

static nand_result_e nand_fmc_pio_start(void *ctx, nand_data_xfer_s *xfer)
{
    SSD_DISCARD(ctx);

    ASSERT(xfer != NULL);
    ASSERT(xfer->fmc_data != NULL);
    ASSERT((xfer->seg_count > 0U) && (xfer->seg_count <= NAND_DATA_SEG_MAX));

    for (BYTE s = 0U; s < xfer->seg_count; s++)
    {
        const nand_data_seg_s *seg = &xfer->seg[s];

        ASSERT(seg->buf != NULL);

        if (xfer->dir == NAND_DATA_DIR_FMC_TO_MEM)
        {
            for (DWORD i = 0U; i < seg->len; i++)
            {
                seg->buf[i] = *xfer->fmc_data;
            }
        }
        else
        {
            for (DWORD i = 0U; i < seg->len; i++)
            {
                *xfer->fmc_data = seg->buf[i];
                __DMB();
            }
        }
    }

    return NAND_RESULT_OK;
}

static nand_result_e nand_fmc_pio_poll(void *ctx, nand_data_xfer_s *xfer)
{
    SSD_DISCARD(ctx);
    SSD_DISCARD(xfer);
    return NAND_RESULT_OK; /* PIO 在 start 内同步完成 */
}

static void nand_fmc_pio_abort(void *ctx, nand_data_xfer_s *xfer)
{
    SSD_DISCARD(ctx);
    SSD_DISCARD(xfer); /* PIO 无在飞状态 */
}

const nand_data_ops_s g_nand_data_ops_pio = {
    .start = nand_fmc_pio_start,
    .poll  = nand_fmc_pio_poll,
    .abort = nand_fmc_pio_abort,
};
