#ifndef NAND_FMC_DMA_H
#define NAND_FMC_DMA_H

#include "ssd_types.h"

/*
 * nand_fmc_dma.h — FMC NAND 数据阶段 MDMA 后端的 target 上下文访问
 *
 * 每个 (ch, ce) 一个上下文；通道从平台 MDMA 池按传输动态申请，不在 target
 * 上静态绑定。nand_data_ops_s 的 ctx 参数即本函数返回的指针。
 */

/**
 * @brief 取指定 target 的数据上下文（静态存储，进程生命周期有效）
 *
 * @param ch 通道号
 * @param ce 片选号
 * @return 上下文指针；调用者按 nand_data_ops_s 的 ctx 参数使用
 */
void *nand_fmc_dma_ctx_get(BYTE ch, BYTE ce);

#endif /* NAND_FMC_DMA_H */
