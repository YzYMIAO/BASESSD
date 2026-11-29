#ifndef PLATFORM_DMA_H
#define PLATFORM_DMA_H

#include "ssd_types.h" /* BYTE/WORD/DWORD/QWORD */

#include <stdint.h>

/*
 * 平台 DMA 抽象接口。
 *
 * 实现在 src/platform/<soc>/：dma.c（USART1 TX + NAND 共享层）、
 * dma_port.c（HAL / 寄存器 / NVIC）。
 * 本头零 HAL 类型：函数签名只含裸类型，供平台内部（usart.c）以裸名
 * #include "dma.h" 消费。
 *
 * NAND/FMC 页数据固定走 MDMA。FMC NAND 没有专用 DMA 请求线；MDMA 用软件
 * 触发的 mem2mem 模拟：read = FMC 固定源、buffer 递增；write 反之。
 * < CW_SIZE 的小传输（Feature / READ ID / 参数页）在 NAND 后端内部走 PIO。
 *
 * MDMA 通道是全局池：任何 target 的任一次传输在开始时 alloc、终态 free；
 * 方向在 alloc 时按需配置，不把通道静态分给某个 target。
 */

/* ── UART TX DMA（USART1；平台内部使用）── */

func_status_e dma_usart_tx_init(void);
void          dma_usart_tx_irq_handler(void);

/* port 接口：由 src/platform/<soc>/dma_port.c 实现；共享 src/platform/dma.c 只转发。 */

/**
 * @brief 初始化 USART1 TX DMA（DMA1_Stream0）
 *
 * 幂等：已成功初始化时直接返回成功，不重配在用的流。运行期重入会中止在飞
 * 传输，控制台 TX 状态机因等不到完成中断而永久阻塞。
 *
 * @return FUNC_STATUS_SUCCESS 已就绪（本次初始化成功或此前已成功）；
 *         FUNC_STATUS_ERROR 底层 DMA 控制器反初始化/初始化失败。
 */
func_status_e dma_port_usart_tx_init(void);
void          dma_port_usart_tx_irq_handler(void);

/* ── NAND/FMC mem2mem（MDMA 通道池）── */

#define DMA_NAND_CHANNEL_COUNT      (16U)    /* H743 MDMA 通道数（RM0433） */
#define DMA_NAND_CHANNEL_NONE       (0xFFU)  /* 无效通道号哨兵 */
#define DMA_NAND_MAX_TRANSFER_BYTES (65535U) /* HAL_MDMA 单次 block 传输上限 */
#define DMA_NAND_SEG_MAX            (8U)     /* 单次 SG 最多段数；与 NAND_DATA_SEG_MAX 对齐 */

typedef enum DMA_NAND_STATE_E
{
    DMA_NAND_STATE_IDLE  = 0, /* 未启动 / 已 abort */
    DMA_NAND_STATE_BUSY  = 1, /* 传输中 */
    DMA_NAND_STATE_DONE  = 2, /* 完成中断已到 */
    DMA_NAND_STATE_ERROR = 3, /* 错误中断已到 */
} dma_nand_state_e;

typedef struct DMA_NAND_SEG_S
{
    void *buf; /* 读方向 = 目的；写方向 = 源；必须非缓存 */
    DWORD len; /* 1~DMA_NAND_MAX_TRANSFER_BYTES */
} dma_nand_seg_s;

/**
 * @brief 初始化 MDMA 通道池（时钟、NVIC、16 个句柄）
 *
 * 幂等。通道的 HAL 方向配置延迟到 alloc 时按需进行。
 *
 * @return FUNC_STATUS_SUCCESS 已就绪；FUNC_STATUS_ERROR 时钟/句柄初始化失败
 * @note 上下文：仅主循环
 */
func_status_e dma_nand_pool_init(void);

/**
 * @brief 绑定 NAND FMC 数据窗口（初始化时一次；传输路径不再逐次传）。
 */
func_status_e dma_nand_set_window(const volatile void *fmc);

/**
 * @brief 从池中申请一条空闲 MDMA 通道
 *
 * 优先复用已配置为同方向的空闲通道；否则任取一条空闲通道重配方向。
 *
 * @param to_mem true = 读方向（FMC 固定源 → 内存递增目的）；false = 写方向
 * @param ch 输出：通道号（0..DMA_NAND_CHANNEL_COUNT-2；最后一条留给 mem2mem 拷贝）
 * @return true 已申请；false 池空或参数非法
 * @note 上下文：仅主循环
 */
BOOL dma_nand_channel_alloc(BOOL to_mem, BYTE *ch);

/**
 * @brief 归还一条通道到池
 *
 * @param ch 通道号；无效 / 未申请时忽略
 * @note 前置：传输已到终态；仍 BUSY 时先 abort
 * @note 上下文：仅主循环
 */
void dma_nand_channel_free(BYTE ch);

/**
 * @brief 启动一次 NAND 数据阶段（1~DMA_NAND_SEG_MAX 段）
 *
 * 单段直接启动；多段由 MDMA linked-list 一次启动，整条链完成只来一次中断。
 * 段顺序即 NAND 数据阶段的字节顺序。
 *
 * @param ch 已通过 dma_nand_channel_alloc(to_mem, &ch) 申请
 * @param to_mem true = 读（FMC 固定源 → 各段目的一致）；false = 写（各段源 → FMC 固定目的）
 * @param fmc FMC 数据窗口
 * @param segs 段表（1~DMA_NAND_SEG_MAX）
 * @param count 段数
 * @return FUNC_STATUS_SUCCESS 已启动；FUNC_STATUS_ERROR 通道未申请 / 方向不符 / 参数非法
 * @note 前置：各段 buffer 位于非缓存段；多段节点在内部非缓存池构造
 * @note 上下文：仅主循环
 */
func_status_e dma_nand_start(BYTE ch, BOOL to_mem, const dma_nand_seg_s *segs, BYTE count);

/**
 * @brief 读取通道传输状态
 *
 * @param ch 通道号
 * @return IDLE / BUSY / DONE / ERROR；DONE/ERROR 在 abort 或重新 alloc 前保持
 * @note 上下文：可 ISR（只读一个 volatile 状态字）
 */
dma_nand_state_e dma_nand_state(BYTE ch);

/**
 * @brief 中止传输并回到 IDLE
 *
 * @param ch 通道号；无效 / 空闲时忽略
 * @note 上下文：仅主循环
 */
void dma_nand_abort(BYTE ch);

/**
 * @brief 查询通道是否已申请且已配置
 *
 * @param ch 通道号
 * @return 是 true；否 false
 */
BOOL dma_nand_channel_is_ready(BYTE ch);

/**
 * @brief 启动一次异步 2D mem2mem 拷贝：count 个 block_len 字节块，块间按 stride 步进
 *
 * 用途：host 线性页 → FC 页缓冲（块 512、目的 stride 544；USER 偏移由调用者加）。
 * 保留 MDMA 通道（NAND 池只用 0..14）；源 32B 对齐时先 clean D-Cache。
 *
 * @param dst        目的首地址
 * @param dst_stride 目的块步进（≥ block_len）
 * @param src        源首地址
 * @param src_stride 源块步进（≥ block_len；= block_len 即连续）
 * @param block_len  每块字节数（1..DMA_NAND_MAX_TRANSFER_BYTES）
 * @param count      块数（1..0xFFFF）
 * @param owner      归属 cookie（完成/错误按它归因；同一时刻只有一笔在飞）
 * @return FUNC_STATUS_SUCCESS 已启动；FUNC_STATUS_ERROR 参数 / 通道忙 / 配置失败
 * @note 异步（仅主循环启动）；目的应为非缓存段。完成经 dma_mem_copy_2d_state(owner) 读取。
 */
func_status_e dma_mem_copy_2d_start(void *dst, DWORD dst_stride, const void *src, DWORD src_stride, DWORD block_len, DWORD count, const void *owner);

/** @brief 查询 owner 的拷贝状态：BUSY / DONE / ERROR；无在飞且无结果为 IDLE。 */
dma_nand_state_e dma_mem_copy_2d_state(const void *owner);

/** @brief 消费 owner 的 DONE/ERROR 结果（回到 IDLE）。 */
void dma_mem_copy_2d_ack(const void *owner);

/** @brief 中止 owner 的在飞拷贝或丢弃其完成结果。 */
void dma_mem_copy_2d_abort(const void *owner);

/** @brief 拷贝通道是否忙（任意 owner）。 */
BOOL dma_mem_copy_2d_busy(void);

/* port 接口：语义与 dma_nand_* 相同，由 dma.c 转发。 */
func_status_e    dma_port_nand_pool_init(void);
BOOL             dma_port_nand_channel_alloc(BOOL to_mem, BYTE *ch);
void             dma_port_nand_channel_free(BYTE ch);
func_status_e    dma_port_nand_set_window(const volatile void *fmc);
func_status_e    dma_port_nand_start(BYTE ch, BOOL to_mem, const dma_nand_seg_s *segs, BYTE count);
func_status_e    dma_port_mem_copy_2d_start(void *dst, DWORD dst_stride, const void *src, DWORD src_stride, DWORD block_len, DWORD count, const void *owner);
dma_nand_state_e dma_port_mem_copy_2d_state(const void *owner);
void             dma_port_mem_copy_2d_ack(const void *owner);
void             dma_port_mem_copy_2d_abort(const void *owner);
BOOL             dma_port_mem_copy_2d_busy(void);
dma_nand_state_e dma_port_nand_state(BYTE ch);
void             dma_port_nand_abort(BYTE ch);
BOOL             dma_port_nand_channel_is_ready(BYTE ch);

#if defined(FC_NAND_TEST_ENABLE)
/* 测试钩子：只有 platform DMA 套件打开；产品路径不定义。 */
DWORD dma_nand_test_read_count(void);
DWORD dma_nand_test_write_count(void);

/**
 * @brief 测试专用：开/关 MDMA 全局 NVIC 中断
 *
 * 用于证明完成状态由中断推进：关闭后传输仍会搬数据，但状态停在 BUSY，
 * 后端必须超时而不是误报成功。
 *
 * @param enabled true 恢复中断；false 屏蔽
 * @note 上下文：仅主循环
 */
void dma_nand_test_set_irq_enabled(BOOL enabled);
void dma_port_nand_test_set_irq_enabled(BOOL enabled);
#endif

#endif /* PLATFORM_DMA_H */
