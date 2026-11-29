/*
 * dma.c — 跨 target 共享的 DMA 服务层
 *
 * 本层提供 UART TX DMA 与 NAND/FMC mem2mem 入口，把请求转发给 port 侧
 * （src/platform/<soc>/dma_port.c）的 HAL/寄存器实现。
 */

#include "dma.h"

#include "ssd_types.h" /* BYTE/WORD/DWORD/QWORD */

/* ── NAND/FMC mem2mem（MDMA）── */

static DWORD s_nand_dma_read_count;
static DWORD s_nand_dma_write_count;

func_status_e dma_usart_tx_init(void)
{
    return dma_port_usart_tx_init();
}

void dma_usart_tx_irq_handler(void)
{
    dma_port_usart_tx_irq_handler();
}

func_status_e dma_nand_pool_init(void)
{
    return dma_port_nand_pool_init();
}

func_status_e dma_nand_set_window(const volatile void *fmc)
{
    return dma_port_nand_set_window(fmc);
}

BOOL dma_nand_channel_alloc(BOOL to_mem, BYTE *ch)
{
    return dma_port_nand_channel_alloc(to_mem, ch);
}

void dma_nand_channel_free(BYTE ch)
{
    dma_port_nand_channel_free(ch);
}

func_status_e dma_nand_start(BYTE ch, BOOL to_mem, const dma_nand_seg_s *segs, BYTE count)
{
    const func_status_e status = dma_port_nand_start(ch, to_mem, segs, count);

    if (status == FUNC_STATUS_SUCCESS)
    {
        if (to_mem != false)
        {
            s_nand_dma_read_count++;
        }
        else
        {
            s_nand_dma_write_count++;
        }
    }
    return status;
}

dma_nand_state_e dma_nand_state(BYTE ch)
{
    return dma_port_nand_state(ch);
}

void dma_nand_abort(BYTE ch)
{
    dma_port_nand_abort(ch);
}

BOOL dma_nand_channel_is_ready(BYTE ch)
{
    return dma_port_nand_channel_is_ready(ch);
}

#if defined(FC_NAND_TEST_ENABLE)
DWORD dma_nand_test_read_count(void)
{
    return s_nand_dma_read_count;
}

DWORD dma_nand_test_write_count(void)
{
    return s_nand_dma_write_count;
}

void dma_nand_test_set_irq_enabled(BOOL enabled)
{
    dma_port_nand_test_set_irq_enabled(enabled);
}
#endif

func_status_e dma_mem_copy_2d_start(void *dst, DWORD dst_stride, const void *src, DWORD src_stride, DWORD block_len, DWORD count, const void *owner)
{
    return dma_port_mem_copy_2d_start(dst, dst_stride, src, src_stride, block_len, count, owner);
}

dma_nand_state_e dma_mem_copy_2d_state(const void *owner)
{
    return dma_port_mem_copy_2d_state(owner);
}

void dma_mem_copy_2d_ack(const void *owner)
{
    dma_port_mem_copy_2d_ack(owner);
}

void dma_mem_copy_2d_abort(const void *owner)
{
    dma_port_mem_copy_2d_abort(owner);
}

BOOL dma_mem_copy_2d_busy(void)
{
    return dma_port_mem_copy_2d_busy();
}
