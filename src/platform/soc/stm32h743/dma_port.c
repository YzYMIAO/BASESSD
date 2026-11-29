/*
 * dma_port.c — stm32h743 DMA 适配层（USART1 TX + NAND/FMC MDMA）
 *
 * 只做硬件相关的事：DMA1_Stream0 / MDMA 句柄、HAL 配置、NVIC、IRQ 转发。
 * 共享 src/platform/dma.c 只转发 dma_usart_tx_* / dma_nand_* 到本文件。
 */

#include "dma_port.h" /* g_dma_handle（__HAL_LINKDMA 需要） */

#include "common.h"
#include "dma.h"
#include "ssd_compiler.h" /* NONCACHEABLE_BUFFER（MDMA link nodes） */
#include "ssd_types.h"
#include "sys_port.h"   /* DMA1_Stream0 / HAL_DMA_* */
#include "usart_port.h" /* g_uart1_handle（__HAL_LINKDMA 需要） */

#include <stdint.h>

DMA_HandleTypeDef g_dma_handle;

/* UART TX DMA 只初始化一次。重入 DeInit 会中止在飞传输：完成中断不再到来，
 * 共享 TX 状态机的 `active` 永远不会清零，环形缓冲写满后 usart_log_write()
 * 永久等在事件上 —— 控制台静默失效，且没有任何错误码暴露。 */
static BYTE s_usart_tx_dma_initialized;

/* ── NAND/FMC mem2mem（MDMA 通道池）──
 *
 * FMC NAND 没有专用 DMA 请求线；这里用 MDMA 的软件触发 mem2mem：
 *   read  = FMC 数据窗口（固定） -> FC buffer（递增）
 *   write = FC buffer（递增）    -> FMC 数据窗口（固定）
 *
 * 16 条 MDMA 通道组成全局池：target 在传输开始时 alloc、终态 free；方向在
 * alloc 时按需配置。数据宽度固定 byte（NAND x8）；FMC/FC buffer 均为非缓存段，
 * 故本路径不做 D-Cache 维护。若未来传入 cacheable buffer，必须 clean/invalidate。
 *
 * 完成由 MDMA 全局中断推进：必须用 HAL_MDMA_Start_IT（HAL_MDMA_Start 不使能
 * CTC/TE 中断）；回调只写状态字，主循环通过 dma_port_nand_state 读取。 */
#define NAND_DMA_BUFFER_TRANSFER_LENGTH (16U)
#define NAND_DMA_BLOCK_COUNT            (1U)
#define NAND_DMA_CHANNEL_STRIDE         (0x40U) /* RM0433 MDMA 通道寄存器步长 */

/* 通道 15 保留给同步 2D mem2mem 拷贝（host chunk → FC 页缓冲）；NAND 池只用 0..14。 */
#define NAND_DMA_POOL_COUNT  (DMA_NAND_CHANNEL_COUNT - 1U)
#define MEM_COPY_DMA_CHANNEL (DMA_NAND_CHANNEL_COUNT - 1U)

static MDMA_HandleTypeDef        s_nand_dma[DMA_NAND_CHANNEL_COUNT];
static const volatile void      *s_nand_fmc_window; /* 初始化时绑定，传输路径不再逐次传 */
static volatile dma_nand_state_e s_nand_state[DMA_NAND_CHANNEL_COUNT];
static BYTE                      s_nand_alloc[DMA_NAND_CHANNEL_COUNT];  /* 1 = 已被 target 申请 */
static volatile BYTE             s_nand_cfg[DMA_NAND_CHANNEL_COUNT];    /* 1 = HAL 已配置；ISR 读 */
static BYTE                      s_nand_to_mem[DMA_NAND_CHANNEL_COUNT]; /* 1 = 读方向 */
static BYTE                      s_nand_pool_ready;

/* 异步 2D 拷贝句柄（保留通道）：block 数 >1、块间按 stride 步进。
 * 配置参数只在变化时重 init；HAL_MDMA_Start_IT + 完成/错误回调只写状态字。 */
static MDMA_HandleTypeDef s_copy_dma;
static BYTE               s_copy_ready;
static DWORD              s_copy_block_len;
static DWORD              s_copy_src_stride;
static DWORD              s_copy_dst_stride;

static volatile BYTE             s_copy_busy;         /* 1 = 传输在飞 */
static volatile dma_nand_state_e s_copy_result;       /* DONE / ERROR（ack 后回 IDLE） */
static volatile const void      *s_copy_owner;        /* 在飞归属 cookie */
static volatile const void      *s_copy_result_owner; /* 完成结果归属 cookie */

/* MDMA linked-list 节点池：每条通道独立一链，最多 DMA_NAND_SEG_MAX-1 个
 * “后续段”节点（node 0 由 Start_IT 的寄存器配置承担）。
 * 节点必须 32B 对齐、MDMA 可见；用 noncacheable_buffer 段，CPU 写完 DSB 再启动。 */
#define NAND_DMA_NODE_STRIDE (64U)

typedef struct NAND_DMA_NODE_S
{
    MDMA_LinkNodeTypeDef node;
    BYTE                 pad[NAND_DMA_NODE_STRIDE - sizeof(MDMA_LinkNodeTypeDef)];
} nand_dma_node_s;

_Static_assert(sizeof(MDMA_LinkNodeTypeDef) <= NAND_DMA_NODE_STRIDE, "MDMA link node exceeds stride");

static nand_dma_node_s s_nand_nodes[DMA_NAND_CHANNEL_COUNT][DMA_NAND_SEG_MAX - 1U] NONCACHEABLE_BUFFER __attribute__((aligned(32)));

/**
 * @brief 初始化 USART1 TX DMA（DMA1_Stream0）
 *
 * 幂等：已成功初始化时直接返回成功，不重配在用的流。
 *
 * @return FUNC_STATUS_SUCCESS 已就绪（本次初始化成功或此前已成功）；
 *         FUNC_STATUS_ERROR HAL_DMA_DeInit/Init 失败。
 */
func_status_e dma_port_usart_tx_init(void)
{
    if (s_usart_tx_dma_initialized != 0U)
    {
        return FUNC_STATUS_SUCCESS;
    }

    __HAL_RCC_DMA1_CLK_ENABLE();
    g_dma_handle.Instance                 = DMA1_Stream0;
    g_dma_handle.Init.Request             = DMA_REQUEST_USART1_TX;
    g_dma_handle.Init.Direction           = DMA_MEMORY_TO_PERIPH;
    g_dma_handle.Init.PeriphInc           = DMA_PINC_DISABLE;
    g_dma_handle.Init.MemInc              = DMA_MINC_ENABLE;
    g_dma_handle.Init.PeriphDataAlignment = DMA_PDATAALIGN_BYTE;
    g_dma_handle.Init.MemDataAlignment    = DMA_MDATAALIGN_BYTE;
    g_dma_handle.Init.Mode                = DMA_NORMAL;
    g_dma_handle.Init.Priority            = DMA_PRIORITY_MEDIUM;
    g_dma_handle.Init.FIFOMode            = DMA_FIFOMODE_DISABLE;
    g_dma_handle.Init.FIFOThreshold       = DMA_FIFO_THRESHOLD_FULL;
    g_dma_handle.Init.MemBurst            = DMA_MBURST_SINGLE;
    g_dma_handle.Init.PeriphBurst         = DMA_PBURST_SINGLE;

    if ((HAL_DMA_DeInit(&g_dma_handle) != HAL_OK) || (HAL_DMA_Init(&g_dma_handle) != HAL_OK))
    {
        return FUNC_STATUS_ERROR;
    }
    __HAL_LINKDMA(&g_uart1_handle, hdmatx, g_dma_handle);
    HAL_NVIC_SetPriority(DMA1_Stream0_IRQn, 4U, 0U);
    HAL_NVIC_EnableIRQ(DMA1_Stream0_IRQn);
    s_usart_tx_dma_initialized = 1U;
    return FUNC_STATUS_SUCCESS;
}

void dma_port_usart_tx_irq_handler(void)
{
    HAL_DMA_IRQHandler(&g_dma_handle);
}

/*
 * DMA1_Stream0 中断入口（向量表名由 startup_stm32h743xx.s 固定）。
 * 本文件即该向量的归属地：USART1 TX 方向的 DMA 完成/错误都从这里进来。
 */
void DMA1_Stream0_IRQHandler(void)
{
    dma_usart_tx_irq_handler();
}

static MDMA_Channel_TypeDef *nand_dma_channel_instance(BYTE ch)
{
    return (MDMA_Channel_TypeDef *)(uintptr_t)(MDMA_Channel0_BASE + ((uintptr_t)ch * NAND_DMA_CHANNEL_STRIDE));
}

static BYTE nand_dma_channel_index(const MDMA_HandleTypeDef *handle)
{
    return (BYTE)(((uintptr_t)handle->Instance - (uintptr_t)MDMA_Channel0_BASE) / NAND_DMA_CHANNEL_STRIDE);
}

static void nand_dma_complete(MDMA_HandleTypeDef *handle)
{
    const BYTE ch = nand_dma_channel_index(handle);

    if (ch < DMA_NAND_CHANNEL_COUNT)
    {
        s_nand_state[ch] = DMA_NAND_STATE_DONE;
    }
}

static void nand_dma_error(MDMA_HandleTypeDef *handle)
{
    const BYTE ch = nand_dma_channel_index(handle);

    if (ch < DMA_NAND_CHANNEL_COUNT)
    {
        s_nand_state[ch] = DMA_NAND_STATE_ERROR;
    }
}

static void nand_dma_abort_channel(BYTE ch)
{
    MDMA_HandleTypeDef *handle = &s_nand_dma[ch];

    /* 以 HAL 状态为准：start 失败可能让 HAL 停在 BUSY，而我们的状态已是 ERROR。 */
    if (HAL_MDMA_GetState(handle) == HAL_MDMA_STATE_BUSY)
    {
        SSD_DISCARD(HAL_MDMA_Abort(handle));
    }
    s_nand_state[ch] = DMA_NAND_STATE_IDLE;
}

static func_status_e nand_dma_handle_config(BYTE ch, BOOL to_mem)
{
    const BYTE          dir    = (to_mem == true) ? 1U : 0U;
    MDMA_HandleTypeDef *handle = &s_nand_dma[ch];

    if ((s_nand_cfg[ch] != 0U) && (s_nand_to_mem[ch] == dir) && (HAL_MDMA_GetState(handle) == HAL_MDMA_STATE_READY))
    {
        return FUNC_STATUS_SUCCESS;
    }

    if (s_nand_cfg[ch] != 0U)
    {
        nand_dma_abort_channel(ch);
        SSD_DISCARD(HAL_MDMA_DeInit(handle));
        s_nand_cfg[ch] = 0U;
    }

    memset(handle, 0, sizeof(*handle));
    handle->Instance                      = nand_dma_channel_instance(ch);
    handle->Init.Request                  = MDMA_REQUEST_SW;
    /* FULL：一次 SW 请求触发完整 transfer / linked-list；BLOCK 会在每个 block
     * 后等待下一次请求，不能用单次启动跑完整条链（HAL 头注释明确 FULL 含链表）。 */
    handle->Init.TransferTriggerMode      = MDMA_FULL_TRANSFER;
    handle->Init.Priority                 = MDMA_PRIORITY_HIGH;
    handle->Init.Endianness               = MDMA_LITTLE_ENDIANNESS_PRESERVE;
    handle->Init.SourceInc                = (dir == 1U) ? MDMA_SRC_INC_DISABLE : MDMA_SRC_INC_BYTE;
    handle->Init.DestinationInc           = (dir == 1U) ? MDMA_DEST_INC_BYTE : MDMA_DEST_INC_DISABLE;
    handle->Init.SourceDataSize           = MDMA_SRC_DATASIZE_BYTE;
    handle->Init.DestDataSize             = MDMA_DEST_DATASIZE_BYTE;
    handle->Init.DataAlignment            = MDMA_DATAALIGN_RIGHT;
    handle->Init.BufferTransferLength     = NAND_DMA_BUFFER_TRANSFER_LENGTH;
    handle->Init.SourceBurst              = MDMA_SOURCE_BURST_SINGLE;
    handle->Init.DestBurst                = MDMA_DEST_BURST_SINGLE;
    handle->Init.SourceBlockAddressOffset = 0;
    handle->Init.DestBlockAddressOffset   = 0;

    if (HAL_MDMA_Init(handle) != HAL_OK)
    {
        return FUNC_STATUS_ERROR;
    }

    handle->XferCpltCallback  = nand_dma_complete;
    handle->XferErrorCallback = nand_dma_error;

    s_nand_to_mem[ch] = dir;
    s_nand_cfg[ch]    = 1U;
    s_nand_state[ch]  = DMA_NAND_STATE_IDLE;
    return FUNC_STATUS_SUCCESS;
}

func_status_e dma_port_nand_set_window(const volatile void *fmc)
{
    if (fmc == NULL)
    {
        return FUNC_STATUS_ERROR;
    }
    s_nand_fmc_window = fmc;
    return FUNC_STATUS_SUCCESS;
}

func_status_e dma_port_nand_pool_init(void)
{
    if (s_nand_pool_ready != 0U)
    {
        return FUNC_STATUS_SUCCESS;
    }

    __HAL_RCC_MDMA_CLK_ENABLE();

    for (BYTE ch = 0U; ch < DMA_NAND_CHANNEL_COUNT; ch++)
    {
        memset(&s_nand_dma[ch], 0, sizeof(s_nand_dma[ch]));
        s_nand_dma[ch].Instance = nand_dma_channel_instance(ch);
    }

    HAL_NVIC_SetPriority(MDMA_IRQn, 4U, 0U);
    HAL_NVIC_EnableIRQ(MDMA_IRQn);
    s_nand_pool_ready = 1U;
    return FUNC_STATUS_SUCCESS;
}

BOOL dma_port_nand_channel_alloc(BOOL to_mem, BYTE *ch)
{
    const BYTE dir       = (to_mem == true) ? 1U : 0U;
    BYTE       candidate = DMA_NAND_CHANNEL_NONE;

    if ((s_nand_pool_ready == 0U) || (ch == NULL))
    {
        return false;
    }

    /* 先找已配置为同方向的空闲通道，避免读写交替时反复重配。 */
    for (BYTE i = 0U; i < NAND_DMA_POOL_COUNT; i++)
    {
        if ((s_nand_alloc[i] == 0U) && (s_nand_cfg[i] != 0U) && (s_nand_to_mem[i] == dir) && (s_nand_state[i] != DMA_NAND_STATE_BUSY))
        {
            candidate = i;
            break;
        }
    }
    if (candidate == DMA_NAND_CHANNEL_NONE)
    {
        for (BYTE i = 0U; i < NAND_DMA_POOL_COUNT; i++)
        {
            if ((s_nand_alloc[i] == 0U) && (s_nand_state[i] != DMA_NAND_STATE_BUSY))
            {
                candidate = i;
                break;
            }
        }
    }
    if (candidate == DMA_NAND_CHANNEL_NONE)
    {
        return false;
    }

    if (nand_dma_handle_config(candidate, to_mem) != FUNC_STATUS_SUCCESS)
    {
        return false;
    }

    s_nand_alloc[candidate] = 1U;
    *ch                     = candidate;
    return true;
}

void dma_port_nand_channel_free(BYTE ch)
{
    if ((ch >= DMA_NAND_CHANNEL_COUNT) || (s_nand_alloc[ch] == 0U))
    {
        return;
    }

    nand_dma_abort_channel(ch);
    s_nand_alloc[ch] = 0U;
}

static void nand_dma_node_reset(MDMA_HandleTypeDef *handle)
{
    handle->FirstLinkedListNodeAddress = NULL;
    handle->LastLinkedListNodeAddress  = NULL;
    handle->LinkedListNodeCounter      = 0U;
    handle->Instance->CLAR             = 0U;
}

/* 构建 segs[1..count-1] 的节点链；segs[0] 由 Start_IT 的通道寄存器承担（HAL 语义：
 * Init/Start 对应 node 0，链表节点是后续段）。 */
static func_status_e nand_dma_node_build(MDMA_HandleTypeDef *handle, BYTE ch, BOOL to_mem, const dma_nand_seg_s *segs, BYTE count)
{
    MDMA_LinkNodeTypeDef *prev = NULL;

    nand_dma_node_reset(handle);

    for (BYTE i = 1U; i < count; i++)
    {
        MDMA_LinkNodeConfTypeDef conf;

        memset(&conf, 0, sizeof(conf));
        conf.Init            = handle->Init;
        conf.SrcAddress      = (to_mem == true) ? (uint32_t)(uintptr_t)s_nand_fmc_window : (uint32_t)(uintptr_t)segs[i].buf;
        conf.DstAddress      = (to_mem == true) ? (uint32_t)(uintptr_t)segs[i].buf : (uint32_t)(uintptr_t)s_nand_fmc_window;
        conf.BlockDataLength = segs[i].len;
        conf.BlockCount      = NAND_DMA_BLOCK_COUNT;

        if (HAL_MDMA_LinkedList_CreateNode(&s_nand_nodes[ch][i - 1U].node, &conf) != HAL_OK)
        {
            return FUNC_STATUS_ERROR;
        }
        if (HAL_MDMA_LinkedList_AddNode(handle, &s_nand_nodes[ch][i - 1U].node, prev) != HAL_OK)
        {
            return FUNC_STATUS_ERROR;
        }
        prev = &s_nand_nodes[ch][i - 1U].node;
    }

    __DSB(); /* 节点在非缓存段：CPU 写完再让 MDMA 读 */
    return FUNC_STATUS_SUCCESS;
}

func_status_e dma_port_nand_start(BYTE ch, BOOL to_mem, const dma_nand_seg_s *segs, BYTE count)
{
    const BYTE dir = (to_mem == true) ? 1U : 0U;

    if ((ch >= DMA_NAND_CHANNEL_COUNT) || (s_nand_alloc[ch] == 0U) || (s_nand_cfg[ch] == 0U) || (s_nand_to_mem[ch] != dir) || (s_nand_state[ch] == DMA_NAND_STATE_BUSY) || (segs == NULL) || (count == 0U) || (count > DMA_NAND_SEG_MAX) || (s_nand_fmc_window == NULL))
    {
        return FUNC_STATUS_ERROR;
    }

    for (BYTE i = 0U; i < count; i++)
    {
        if ((segs[i].buf == NULL) || (segs[i].len == 0U) || (segs[i].len > DMA_NAND_MAX_TRANSFER_BYTES))
        {
            return FUNC_STATUS_ERROR;
        }
    }

    if (nand_dma_node_build(&s_nand_dma[ch], ch, to_mem, segs, count) != FUNC_STATUS_SUCCESS)
    {
        s_nand_state[ch] = DMA_NAND_STATE_ERROR;
        return FUNC_STATUS_ERROR;
    }

    const void *src = (dir == 1U) ? (const void *)s_nand_fmc_window : segs[0].buf;
    void       *dst = (dir == 1U) ? segs[0].buf : (void *)s_nand_fmc_window;

    s_nand_state[ch] = DMA_NAND_STATE_BUSY;
    if (HAL_MDMA_Start_IT(&s_nand_dma[ch], (uint32_t)(uintptr_t)src, (uint32_t)(uintptr_t)dst, segs[0].len, NAND_DMA_BLOCK_COUNT) != HAL_OK)
    {
        s_nand_state[ch] = DMA_NAND_STATE_ERROR;
        return FUNC_STATUS_ERROR;
    }

    return FUNC_STATUS_SUCCESS;
}

dma_nand_state_e dma_port_nand_state(BYTE ch)
{
    if (ch >= DMA_NAND_CHANNEL_COUNT)
    {
        return DMA_NAND_STATE_ERROR;
    }
    return s_nand_state[ch];
}

void dma_port_nand_abort(BYTE ch)
{
    if (ch < DMA_NAND_CHANNEL_COUNT)
    {
        nand_dma_abort_channel(ch);
    }
}

BOOL dma_port_nand_channel_is_ready(BYTE ch)
{
    return ((ch < DMA_NAND_CHANNEL_COUNT) && (s_nand_alloc[ch] != 0U) && (s_nand_cfg[ch] != 0U)) ? true : false;
}

/*
 * MDMA 全局中断入口（向量表名由 startup_stm32h743xx.s 固定）。
 * HAL 内部按 MDMA->GISR0 的通道位早退；只遍历已配置通道。
 */
void MDMA_IRQHandler(void)
{
    for (BYTE ch = 0U; ch < DMA_NAND_CHANNEL_COUNT; ch++)
    {
        if (s_nand_cfg[ch] != 0U)
        {
            HAL_MDMA_IRQHandler(&s_nand_dma[ch]);
        }
    }

    /* 保留通道：异步 2D 页拷贝（完成/错误只写状态字，重活在主循环）。 */
    if (s_copy_ready != 0U)
    {
        HAL_MDMA_IRQHandler(&s_copy_dma);
    }
}

static void mem_copy_dma_complete(MDMA_HandleTypeDef *handle)
{
    SSD_DISCARD(handle);
    s_copy_result       = DMA_NAND_STATE_DONE;
    s_copy_result_owner = s_copy_owner;
    s_copy_busy         = 0U;
}

static void mem_copy_dma_error(MDMA_HandleTypeDef *handle)
{
    SSD_DISCARD(handle);
    s_copy_result       = DMA_NAND_STATE_ERROR;
    s_copy_result_owner = s_copy_owner;
    s_copy_busy         = 0U;
}

/**
 * @brief 同步 2D mem2mem 拷贝：count 个 block_len 字节块，块间按各自 stride 步进
 *
 * 用途：host 线性页 → FC 页缓冲（块 512、目的 stride 544；USER 偏移由调用者加）。
 * 使用保留的 MDMA 通道 15；源可能是未对齐的可缓存 host buffer（USB / CLI / 测试），
 * 故按覆盖整段的 32B 边界 clean D-Cache，不能因首地址未对齐而跳过。
 *
 * @param dst        目的首地址
 * @param dst_stride 目的块步进（≥ block_len）
 * @param src        源首地址
 * @param src_stride 源块步进（≥ block_len；= block_len 即连续）
 * @param block_len  每块字节数（1..DMA_NAND_MAX_TRANSFER_BYTES）
 * @param count      块数（1..0xFFFF）
 * @return FUNC_STATUS_SUCCESS；FUNC_STATUS_ERROR 参数 / 配置 / DMA / 超时
 * @note 同步（仅主循环）；目的应为非缓存段，否则调用者负责 invalidate。
 */
func_status_e dma_port_mem_copy_2d_start(void *dst, DWORD dst_stride, const void *src, DWORD src_stride, DWORD block_len, DWORD count, const void *owner)
{
    if ((dst == NULL) || (src == NULL) || (owner == NULL) || (block_len == 0U) || (block_len > DMA_NAND_MAX_TRANSFER_BYTES) || (count == 0U) || (count > 0xFFFFU) || (dst_stride < block_len) || (src_stride < block_len) || (src_stride > DMA_NAND_MAX_TRANSFER_BYTES) || (dst_stride > DMA_NAND_MAX_TRANSFER_BYTES))
    {
        return FUNC_STATUS_ERROR;
    }

    __HAL_RCC_MDMA_CLK_ENABLE();

    if ((s_copy_ready == 0U) || (s_copy_block_len != block_len) || (s_copy_src_stride != src_stride) || (s_copy_dst_stride != dst_stride))
    {
        if (s_copy_ready != 0U)
        {
            SSD_DISCARD(HAL_MDMA_DeInit(&s_copy_dma));
        }

        memset(&s_copy_dma, 0, sizeof(s_copy_dma));
        s_copy_dma.Instance                      = nand_dma_channel_instance(MEM_COPY_DMA_CHANNEL);
        s_copy_dma.Init.Request                  = MDMA_REQUEST_SW;
        s_copy_dma.Init.TransferTriggerMode      = MDMA_FULL_TRANSFER;
        s_copy_dma.Init.Priority                 = MDMA_PRIORITY_HIGH;
        s_copy_dma.Init.Endianness               = MDMA_LITTLE_ENDIANNESS_PRESERVE;
        s_copy_dma.Init.SourceInc                = MDMA_SRC_INC_BYTE;
        s_copy_dma.Init.DestinationInc           = MDMA_DEST_INC_BYTE;
        s_copy_dma.Init.SourceDataSize           = MDMA_SRC_DATASIZE_BYTE;
        s_copy_dma.Init.DestDataSize             = MDMA_DEST_DATASIZE_BYTE;
        s_copy_dma.Init.DataAlignment            = MDMA_DATAALIGN_RIGHT;
        s_copy_dma.Init.BufferTransferLength     = 32U;
        s_copy_dma.Init.SourceBurst              = MDMA_SOURCE_BURST_SINGLE;
        s_copy_dma.Init.DestBurst                = MDMA_DEST_BURST_SINGLE;
        s_copy_dma.Init.SourceBlockAddressOffset = (int32_t)src_stride - (int32_t)block_len;
        s_copy_dma.Init.DestBlockAddressOffset   = (int32_t)dst_stride - (int32_t)block_len;

        if (HAL_MDMA_Init(&s_copy_dma) != HAL_OK)
        {
            s_copy_ready = 0U;
            return FUNC_STATUS_ERROR;
        }

        s_copy_dma.XferCpltCallback  = mem_copy_dma_complete;
        s_copy_dma.XferErrorCallback = mem_copy_dma_error;

        s_copy_block_len  = block_len;
        s_copy_src_stride = src_stride;
        s_copy_dst_stride = dst_stride;
        s_copy_ready      = 1U;
    }

    if (s_copy_busy != 0U)
    {
        return FUNC_STATUS_ERROR; /* 在飞：调用者稍后重试 */
    }

    /* 上次错误/中止可能让 HAL 停在 BUSY：先收口，避免后续每次 start 都失败。 */
    if (HAL_MDMA_GetState(&s_copy_dma) != HAL_MDMA_STATE_READY)
    {
        SSD_DISCARD(HAL_MDMA_Abort(&s_copy_dma));
    }

    /* 源可能未 32B 对齐：clean 范围必须向下/向上扩到整条 cache line。
     * 只按首地址对齐与否决定是否 clean，会把「首行尾部 + 其余行」留成旧数据
     * （DMA 读物理内存），表现为页首少量字节静默错误。 */
    {
        const uintptr_t src_addr   = (uintptr_t)src;
        const uintptr_t clean_addr = src_addr & ~(uintptr_t)31U;
        const QWORD     src_bytes  = ((QWORD)src_stride * (QWORD)(count - 1U)) + (QWORD)block_len + (QWORD)(src_addr - clean_addr);
        const QWORD     clean_size = (src_bytes + 31U) & ~(QWORD)31U;

        // SCB_CleanDCache_by_Addr 的 size 是 int32；本平台缓冲远小于该上界。
        if (clean_size > (QWORD)INT32_MAX)
        {
            return FUNC_STATUS_ERROR;
        }
        SCB_CleanDCache_by_Addr((uint32_t *)clean_addr, (int32_t)clean_size);
    }

    s_copy_result       = DMA_NAND_STATE_BUSY;
    s_copy_owner        = owner;
    s_copy_result_owner = NULL;
    s_copy_busy         = 1U;

    if (HAL_MDMA_Start_IT(&s_copy_dma, (uint32_t)(uintptr_t)src, (uint32_t)(uintptr_t)dst, block_len, count) != HAL_OK)
    {
        s_copy_busy   = 0U;
        s_copy_owner  = NULL;
        s_copy_result = DMA_NAND_STATE_ERROR;
        return FUNC_STATUS_ERROR;
    }

    return FUNC_STATUS_SUCCESS;
}

dma_nand_state_e dma_port_mem_copy_2d_state(const void *owner)
{
    if (owner == NULL)
    {
        return DMA_NAND_STATE_IDLE;
    }

    if (s_copy_busy != 0U)
    {
        return (s_copy_owner == owner) ? DMA_NAND_STATE_BUSY : DMA_NAND_STATE_IDLE;
    }

    if (s_copy_result_owner == owner)
    {
        return s_copy_result;
    }

    return DMA_NAND_STATE_IDLE;
}

void dma_port_mem_copy_2d_ack(const void *owner)
{
    if ((s_copy_busy == 0U) && (s_copy_result_owner == owner))
    {
        s_copy_result       = DMA_NAND_STATE_IDLE;
        s_copy_result_owner = NULL;
    }
}

void dma_port_mem_copy_2d_abort(const void *owner)
{
    if ((s_copy_busy != 0U) && (s_copy_owner == owner))
    {
        SSD_DISCARD(HAL_MDMA_Abort(&s_copy_dma));
        s_copy_busy         = 0U;
        s_copy_owner        = NULL;
        s_copy_result       = DMA_NAND_STATE_IDLE;
        s_copy_result_owner = NULL;
    }
    else if ((s_copy_busy == 0U) && (s_copy_result_owner == owner))
    {
        s_copy_result       = DMA_NAND_STATE_IDLE;
        s_copy_result_owner = NULL;
    }
}

BOOL dma_port_mem_copy_2d_busy(void)
{
    return (s_copy_busy != 0U) ? true : false;
}
#if defined(FC_NAND_TEST_ENABLE)
void dma_port_nand_test_set_irq_enabled(BOOL enabled)
{
    if (enabled != false)
    {
        HAL_NVIC_EnableIRQ(MDMA_IRQn);
    }
    else
    {
        HAL_NVIC_DisableIRQ(MDMA_IRQn);
    }
}
#endif
