#ifndef FTL_CAPACITY_H
#define FTL_CAPACITY_H

/*
 * ftl_capacity.h — FTL 容量与固定元数据区布局的公共派生量
 *
 * 这些量由 nand_config / ftl_geometry 的几何推导；集中在本头，避免
 * controller / usb / 诊断代码为了容量宏直接 include metadata / allocator 内部头。
 */

#include "ftl_geometry.h"

/* ── 固定元数据区块布局（per-plane 块号）── */
#define FTL_METADATA_BASE_BLOCK (0U)
#define DIR_CKPT_POOL_BLOCKS    (32U)
#define CHECKPOINT_POOL_BLOCKS  (8U)
#define BBT_POOL_BLOCKS         (2U)
#define JOURNAL_BLOCKS          (CW_NUM)
#define JOURNAL_BLOCK_COUNT     (JOURNAL_BLOCKS)

#define DIR_CKPT_BLOCK0        (FTL_METADATA_BASE_BLOCK)
#define CHECKPOINT_BLOCK0      (DIR_CKPT_BLOCK0 + DIR_CKPT_POOL_BLOCKS)
#define BBT_BLOCK              (CHECKPOINT_BLOCK0 + CHECKPOINT_POOL_BLOCKS)
#define JOURNAL_BLOCK0         (BBT_BLOCK + BBT_POOL_BLOCKS)
#define FTL_METADATA_BLOCK_END (JOURNAL_BLOCK0 + JOURNAL_BLOCK_COUNT)

/* L2P region 日志区（固定预留）。 */
#define L2P_LOG_IDEAL_BLOCKS     ((L2P_REGIONS_PER_INSTANCE + PAGES_PER_BLOCK - 1U) / PAGES_PER_BLOCK)
#define L2P_REGION_COPIES        ((DWORD)(PLANE_NUM))
#define L2P_LOG_BLOCKS_TOTAL     (3U * L2P_LOG_IDEAL_BLOCKS)
#define L2P_LOG_BLOCKS_PER_PLANE (((L2P_LOG_BLOCKS_TOTAL + PLANE_NUM - 1U) / PLANE_NUM))
#define L2P_LOG_BLOCK0           (FTL_METADATA_BLOCK_END)
#define L2P_LOG_AREA_END         (L2P_LOG_BLOCK0 + L2P_LOG_BLOCKS_PER_PLANE)

/* flush_pba[] 的副本位置 = 承载 plane。当前 Directory 格式只存主 + 备两个 PBA，
 * metadata.h 用断言把副本数钉在 2；改 PLANE_NUM 必须同步扩展格式。 */
#define L2P_COPY_PRIMARY (0U)
#define L2P_COPY_BACKUP  (1U)

/* 共享 metadata spare（仅补固定元数据分区的 BAD 缺额）。 */
#define MD_SPARE_BLOCK0           (L2P_LOG_AREA_END)
#define MD_SPARE_BLOCKS_PER_PLANE (4U)
#define FTL_METADATA_AREA_END     (MD_SPARE_BLOCK0 + MD_SPARE_BLOCKS_PER_PLANE)

/* ── OP / Spare 保留池 ── */
#define FTL_OP_PERCENT           (10U)
#define FTL_OP_BLOCKS_PER_PLANE  ((BLOCKS_PER_PLANE * FTL_OP_PERCENT) / 100U)
#define FTL_OP_POOL_CAP          ((FTL_OP_BLOCKS_PER_PLANE) > 0U ? (FTL_OP_BLOCKS_PER_PLANE) : 1U)
#define FTL_SPARE_POOL_PER_PLANE (50U)

/* ── 用户容量 ──
 *
 * 主机可见的最大 LBA = 实际可用于用户数据的块 × 每块 CW 数。
 *
 * ⚠ `FTL_IU_TOTAL`（= 全部物理 CW）是**映射表寻址空间**，不是主机容量：
 *   它把固定元数据、OP 预留、Spare、L2P 日志区全算成了可写空间。直接拿它当容量
 *   会超卖，写满后 Free/OP 池耗尽、GC 没有搬移目标，前台写入失败。
 *
 * 每 plane 的预算：
 *   FTL_METADATA_AREA_END（98 = 固定元数据 46 + L2P 日志区 48 + shared spare 4）
 * + FTL_OP_BLOCKS_PER_PLANE（204，10% GC headroom）
 * + FTL_SPARE_POOL_PER_PLANE（50，坏块替换）
 * = 352 blocks/plane；数据块 = 2048 − 352 = 1696/plane，全设备 3392。
 * 当前几何：3392 × 64 × 4 = 868,352 LBA = 424 MiB（不是 512/437 MiB）。
 *
 * ⚠ L2P 日志区必须计入：它是固定预留的元数据区（4 MiB 表本体 × 2 份副本
 *   = 8 MiB，再留 1× 工作余量 = 12 MiB = 96 gblocks 的 L2）。若从 Free Pool
 *   动态分配且不扣容量，日志碎片会吃掉用户容量（实测可达 1076 块 / 134 MiB），
 *   导致容量未满就写失败。
 * ⚠ shared metadata spare 也必须计入：它是固定元数据分区的坏块替换池
 *   （BBT + sparing 的主流形态，见 metadata.h）。 */
#define FTL_HOST_DATA_BLOCKS_PER_INSTANCE (FTL_BLOCK_TOTAL - ((FTL_METADATA_AREA_END + FTL_OP_BLOCKS_PER_PLANE + FTL_SPARE_POOL_PER_PLANE) * PLANE_NUM))

/* 运行时 L2P 映射空间上限（不扣除实际坏块）。
 * host LBA 是 DWORD（32 位地址字）；静态上限由下方断言证明装得下。 */
#define FTL_LBA_MAX ((DWORD)((QWORD)FTL_HOST_DATA_BLOCKS_PER_INSTANCE * PAGES_PER_BLOCK * CW_NUM * DIE_MAX))

/* 静态上限版本（仅编译期断言）。
 *
 * 全局 LBA 上限 = 每实例数据块 × 每块 CW × 设备维度数
 * （每 (ch,ce,lun) 是独立 FTL 实例；单 die 时 3392×256 = 868,352 = 424 MiB）。
 * ⚠ 这是 **L2P 映射空间上限**，不是主机最终可见容量：开机按实际坏块扣减后，
 *   对外一律以 `ssd_ctl_s.host_lba_max` 为准。 */
#define FTL_LBA_MAX_AT_MAX_QWORD ((QWORD)FTL_HOST_DATA_BLOCKS_PER_INSTANCE * PAGES_PER_BLOCK * CW_NUM * FTL_DIE_MAX)
#define FTL_LBA_MAX_AT_MAX       ((DWORD)FTL_LBA_MAX_AT_MAX_QWORD)

_Static_assert(FTL_LBA_MAX_AT_MAX_QWORD <= (QWORD)UINT32_MAX, "LBA 超出 DWORD 位宽：需先改地址模型");

/* 主机可见容量（字节，编译期上界）。 */
#define FTL_HOST_CAPACITY_BYTES ((QWORD)FTL_LBA_MAX * FTL_IU_BYTES)

#endif /* FTL_CAPACITY_H */
