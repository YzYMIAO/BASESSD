#ifndef TEST_PLATFORM_H
#define TEST_PLATFORM_H

#include "munit.h"

/*
 * 平台层板端 UT（当前只有 /platform/dma/）。
 *
 * 实验性质：验证 MDMA mem2mem 固定源/递增目的能否搬 FMC NAND 单页，
 * 并与 PIO 路径做数据一致性对比。默认只在 UT=PLATFORM（或全量 UT）编入。
 */

extern MunitTest g_platform_dma_tests[];

#endif /* TEST_PLATFORM_H */
