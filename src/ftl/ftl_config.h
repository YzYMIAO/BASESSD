#ifndef FTL_CONFIG_H
#define FTL_CONFIG_H

/* header-only: config */

/*
 * ftl_config.h — FTL 私有配置 + 地址编码（LBA / PBA）
 *
 * 几何推导与几何编译期自检已移到 **ftl_geometry.h**：那些量 HIL 也要用，
 * 属于公共契约，不能藏在会拖入 FC 头的私有配置里。
 * 本文件保留地址编码：
 *        LBA 侧：映射单元（IU = 1 CW = 512 B）、页基址、页内 CW、物理 plane、pair 窗口；
 *        PBA 侧：系统物理地址 `DWORD` 的位序、字段提取、与 PAA 的字段重排。
 *      LBA 与 PBA 的低 3 位 [plane:1][cw:2] 是同一套编码（编码宏在 nand_config.h）。
 *
 * ⚠ 芯片内地址 PAA（`DWORD`）与展开式地址 `nand_addr_s` **不在本文件**——它们是
 *   器件域的事实，在 **nand/nand_config.h**。PBA↔PAA 的转换函数在本文件，因为 PBA 是
 *   FTL 的地址货币（`pba_to_paa()` 一次转出 PAA 才跨进 FC）。
 *
 * ── 几何量（include/nand/nand_config.h）──
 *   PAGE_MAIN_SIZE     2048 B   页主区（一页可放 512 条 4B PBA）
 *   PAGES_PER_BLOCK    64       每块页数
 *   PLANE_NUM          2        每 die plane 数
 *   BLOCKS_PER_PLANE   2048     每 plane 块数
 *   LUN_NUM            1        器件每片选 LUN 数（ONFI logical_units 的编译期上界）
 *   CW_NUM             4        每页 codeword 数（= 每页扇区数 = 映射单元数）
 *   MEDIA_CW_USER_SIZE  512 B   每 CW 用户数据区（media_layout.h；= CW_SIZE − 2×8B 头尾）
 *
 * ── 容量公式（怎么算出来）──
 *   CW 总数    = FTL_BLOCK_TOTAL × PAGES_PER_BLOCK × CW_NUM        （每实例）
 *   region 数  = CW 总数 ÷ 每 region 条目数                        （每实例）
 *   条目总数   = region 数 × 每 region 条目数 × DIE_MAX       （= FTL_IU_TOTAL）
 *   映射容量   = 条目总数 × 每 CW 用户字节
 *   主机容量   = 数据块数 × 每块 CW 数 × 每 CW 用户字节
 *                （数据块 = 总块数 − 固定元数据 − OP − Spare；见 ftl.h FTL_LBA_MAX）
 *
 * ⚠ **元数据区布局不在这里**——哪个分区占哪些块、每个池多大、每条 record 占几页、
 *   运行期分区表 `g_ftl_partitions[]`，全部在 **ftl/metadata.h**（运行期表在
 *   src/ftl/metadata.c）。那是 metadata 模块的事实来源，不是"配置"。
 * ⚠ 本文件只依赖 nand_config.h（器件地址宽度）与 ftl_geometry.h（公共几何），
 *   不引 l2p_cache/metadata，以免循环包含。
 */

#include "assertion.h" /* ASSERT —— CW 级地址辅助的参数自检 */
#include "bit_ops.h"
#include "field_mask.h"
#include "ftl_geometry.h" /* 公共几何量 / 拓扑入口 */
#include "ftl_type.h"     /* DWORD —— CW 级地址辅助的形参/返回类型 */
#include "nand_config.h"  /* NAND 地址宽度 / PAA 布局 */

#include <stddef.h>
#include <stdint.h>

/* ── 跨模块配置（无模块归属的调参）── */

/* 一次读返回的用户数据大小 = 4 CW × 512B。 */
#define FTL_READ_USER_SIZE (2048U)

/* 提交背压（池空 / QUEUE 满）的等待上限。模块 deadline 必须 > NAND 超时 + 余量。 */
#define FTL_SUBMIT_TIMEOUT_MS (10U)

/* 顺序流检测阈值（本仓自定，FTL 自判）：同一方向连续 LBA 累计达到 64 条
 * （32 KiB = 两个 16 KiB host 传输段）才认为进入顺序流，允许开 cache 序列。
 * 依据：本阈值是工程取值（两个 16 KiB 传输段），没有对应的论文 / 规范参数；
 * 形态上对齐 DRAM-less 分支"顺序访问按整页 / 整段落盘"的处理（DFTL，Gupta et al.,
 * ASPLOS'09；见 docs/design/storage_controller_design.md 的经典论文清单）。
 * 阈值只用于过滤单个随机请求，不是 QoS 参数。
 * ⚠ host 传输段（USB 16 KiB）只是 LBA 流的一次交付，不是本阈值的作用域——
 *   跨段连续由 seq->next_lba 延续，见 docs/design/ftl_design.md §3.16。 */
#define FTL_STREAM_MIN_LBAS (64U)

/* ══════════════════════════════════════════════════════════════════
 * 三、地址编码（LBA 侧 + PBA 侧）
 *
 * ── §三.1 LBA 侧（IU = CW = 512 B）──
 *
 * 映射粒度 = 映射单元（IU）= 1 个 CW = 512 B（FTL_IU_BYTES 见 ftl_geometry.h）。
 * LBA 与 PBA 的低 3 位同一套编码 [plane:1][cw:2]（nand_config.h「共享低位编码」）：
 *
 *     LBA 低位   [plane:1][cw:2]   ← 页内位置，与 PBA 逐位相同
 *     页基址     LBA & ~(CW_NUM-1) ← 低 2 位（cw）清零，plane 位仍在 bit CW_WIDTH
 *     页索引     LBA >> CW_WIDTH   ← 页粒度地址（bit 0 = plane，与 internal_lba 同）
 *
 * ⚠ 「页基址」不是页号：bit CW_WIDTH 仍是 plane 位。同一 LBA 段内相邻 4 个
 *   LBA（同一 plane 位）共用一页；相邻 8 个 LBA 覆盖一对 plane 页。
 *
 * 物理 plane 必须与 LBA 的 plane 位一致：FC 侧 desc->meta 的低 3 位由**物理**
 * plane/cw 铸出（fc_interface.h），页内 META 存的就是「本 CW 的扇区 LBA」。若两者
 * 不一致，写进去的 META 会指向另一个 LBA，GC 反查/读校验都会错。
 * ══════════════════════════════════════════════════════════════════ */

/* 单物理块 / 单个 Super Block 的 CW 容量。
 * ⚠ `bst_block_s.valid_count` 是**单物理块**计数（0..FTL_CW_PER_BLOCK）；
 *   victim 评分的 `valid_cw` 是各 plane 之和（0..FTL_CW_PER_SB）。两者不可混用。 */
#define FTL_CW_PER_BLOCK (PAGES_PER_BLOCK * CW_NUM)
#define FTL_CW_PER_SB    (PLANE_NUM * FTL_CW_PER_BLOCK)

/* 一对 plane 页覆盖的 LBA 数（8 = 2 plane × 4 CW） */
#define FTL_LBA_PER_PAIR (PLANE_NUM * CW_NUM)
/* cw_bitmap 是 BYTE：FTL_LBA_PER_PAIR 超过 8 会在 pend_req_s 里静默截断。 */
_Static_assert(FTL_LBA_PER_PAIR <= 8U, "cw_bitmap 是 BYTE；PLANE_NUM*CW_NUM 超过 8 会静默截断");

/* 一个 pair 页的 flat CW 全掩码（bit = plane*CW_NUM+cw）。
 * cache read/write 批次共用，避免各模块重复写 `(1U << (PLANE_NUM*CW_NUM))-1`。 */
#define FTL_CACHE_FULL_CW GENMASK((PLANE_NUM * CW_NUM) - 1U, 0U)

/**
 * @brief LBA → 页基址（低 CW_WIDTH 位 = cw 清零；plane 位保留）
 *
 * @param lba 逻辑地址
 * @return 页基址（bit CW_WIDTH 仍是 plane 位，不是页号）
 */
static inline DWORD ftl_lba_page_base(DWORD lba)
{
    const DWORD page_base = lba & ~(CW_NUM - 1U);

    return page_base;
}

/**
 * @brief LBA → 页内 CW 号（0..CW_NUM-1）
 *
 * @param lba 逻辑地址
 * @return CW 号
 */
static inline BYTE ftl_lba_cw(DWORD lba)
{
    const BYTE cw = lba & (CW_NUM - 1U);

    return cw;
}

/**
 * @brief LBA → 该 LBA 应落在的**物理 plane**（bit CW_WIDTH 起，与 PBA 的 plane 位同源）。
 * 写路径按它选 plane、GC/WL 按它校验搬移目标 plane——「物理 plane == LBA 的 plane 位」
 * 是页内 META 可自洽还原 LBA 的前提（见本节头）。
 *
 * @param lba 逻辑地址
 * @return 物理 plane 号（0..PLANE_NUM-1）
 */
static inline BYTE ftl_lba_plane(DWORD lba)
{
    const BYTE plane = (lba >> CW_WIDTH) & (PLANE_NUM - 1U);

    return plane;
}

/**
 * @brief 页基址 + CW 号 → LBA（ftl_lba_page_base 的逆）
 *
 * @param page_base 页基址
 * @param cw 页内 CW 号
 * @return 逻辑地址
 */
static inline DWORD ftl_lba_make(DWORD page_base, BYTE cw)
{
    const DWORD lba = page_base | cw;

    return lba;
}

/**
 * @brief LBA → 它在「pair 窗口」内的槽位号（0..FTL_LBA_PER_PAIR-1 = 该 LBA 的 CW 在
 * flat 位图中的**绝对编号**）。
 * 写缓冲的 occupied 与命令的 cw_bitmap 都是这个 flat 布局（bit = plane*CW_NUM + cw），
 * 且 LBA 低 3 位就是 [plane][cw] ⇒ 槽位号 = plane*CW_NUM + cw。
 *
 * @param lba 逻辑地址
 * @return flat 位图中的绝对编号（0..FTL_LBA_PER_PAIR-1）
 */
static inline BYTE ftl_lba_pair_slot(DWORD lba)
{
    const BYTE slot = (ftl_lba_plane(lba) * CW_NUM) + ftl_lba_cw(lba);

    return slot;
}

/**
 * @brief LBA → 页索引（bit 0 = plane，与 PBA 的 plane 位对齐）
 *
 * @param lba 逻辑地址
 * @return 页粒度地址（含 plane 位）
 */
static inline DWORD ftl_lba_page(DWORD lba)
{
    const DWORD page = lba >> CW_WIDTH;

    return page;
}

/**
 * @brief LBA → 所属「pair 窗口」基址（8 个 LBA 一组：低 3 位全清零）
 *
 * @param lba 逻辑地址
 * @return pair 窗口基址（FTL_LBA_PER_PAIR 对齐）
 */
static inline DWORD ftl_lba_pair_base(DWORD lba)
{
    const DWORD base = lba & ~(FTL_LBA_PER_PAIR - 1U);

    return base;
}

/**
 * @brief LBA 是否 pair 对齐（低 3 位全 0）。
 *
 * @param lba 逻辑地址
 * @return true = 对齐（可以是一个 pair 窗口 / cache 序列窗口的起点）
 *
 * @note pair 对齐判据只在这里定义一份；cache 序列起点、CLI pair 诊断与
 *       `ftl_confirm_write` 的窗口基址断言都走它（C9：同一语义一套判据）。
 */
static inline BOOL ftl_lba_is_pair_aligned(DWORD lba)
{
    const BOOL aligned = ((lba & (FTL_LBA_PER_PAIR - 1U)) == 0U);

    return aligned;
}

/* ══════════════════════════════════════════════════════════════════
 * §三.2 PBA 侧（系统物理地址）
 *
 * 本工程有三套地址，位序**刻意不同**，各司其职：
 *
 *   PAA（DWORD）  芯片内地址，低位优先 [CW:2][PAGE:6][PLANE:1][BLOCK:11][LUN]
 *                      —— 位序由 MT29F4G08 的 BA6/PA 规则决定，**不可随意改**；
 *                         paa_to_nand_row() 负责把它编成器件的行地址。
 *                         **定义于 nand/nand_config.h（器件域）**。
 *   PBA（DWORD）  系统物理地址，低位优先 [CW:2][PLANE:1][PAGE:6][BLOCK:11][LUN][CE][CH]
 *                      —— 位序由本工程自定，**按 LBA 的结构排**（见下）；
 *                         L2P 表 / Journal / BST 存的就是它。**就是本节**。
 *   LBA               逻辑地址，与 PBA 逐位同构：[CH][CE][LUN][BLOCK][PAGE][PLANE][CW]
 *                      —— 低 3 位 = [plane:1][cw:2]，与 PBA 的低 3 位同一套编码。
 *
 * 为什么 PBA 不跟 PAA 共用位序：PAA 的 plane 在 page 之上（BA6 决定），
 * 而 FTL 的页号 internal_lba 里 plane 是最低位（plane1 = internal_lba + 1）。
 * 让 PBA 跟随 LBA 而不是 PAA，`LBA >> CW_WIDTH` 才逐位等于 internal_lba，
 * 今天所有 `+1` 约定与 L2P 编号才不用改。
 *
 * 代价：pba_to_paa() / paa_to_pba() 是**真正的字段重排**，不是掩码截取。
 * 收益：desc->paa 与 desc->meta 可用同一个 plane_cw 公式造出（基值不同）。
 *
 * PBA 位宽根据芯片实际参数（CH_NUM、CE_NUM、LUN_ADDR_WIDTH 等）自动计算。
 * 某宽度为 0 时对应位域不占用 PBA 编码空间。
 * ══════════════════════════════════════════════════════════════════ */

/* PBA 拓扑位宽：按硬件配置的最大值预留 */
#define PBA_CE_WIDTH (2U) /* CE 位宽，支持最多 4 CE */
#define PBA_CH_WIDTH (2U) /* CH 位宽，支持最多 4 CH */

/* PBA 移位（低位优先）。⚠ plane 在 page **之下**，与 PAA 相反。
 * ⚠ plane 的移位就是 PLANE_CW_SHIFT（= CW_WIDTH），与 LBA 的低 3 位同源
 *   —— 该宏在 nand_config.h，因为 FC 侧铸 desc->meta 也要用它。 */
#define PBA_CW_SHIFT    (0U)
#define PBA_PAGE_SHIFT  (PLANE_CW_SHIFT + PLANE_ADDR_WIDTH)  /* = 3 */
#define PBA_BLOCK_SHIFT (PBA_PAGE_SHIFT + PAGE_ADDR_WIDTH)   /* = 9 */
#define PBA_LUN_SHIFT   (PBA_BLOCK_SHIFT + BLOCK_ADDR_WIDTH) /* = 20 */
#define PBA_CE_SHIFT    (PBA_LUN_SHIFT + LUN_ADDR_WIDTH)
#define PBA_CH_SHIFT    (PBA_CE_SHIFT + PBA_CE_WIDTH)

/* PBA 字段掩码（已移位；FIELD_GET / FIELD_PREP 的唯一掩码来源）。
 * *_FIELD 与 SSD_FIELD_MASK 的宽度掩码不是同一坐标：前者可直接做字段抽取/拼装，
 * 后者只用于值截断。LUN 宽度为 0 时字段掩码为 0（FIELD_* 对 0 掩码安全）。 */
#define PBA_CW_FIELD    GENMASK(PBA_CW_SHIFT + CW_WIDTH - 1U, PBA_CW_SHIFT)
#define PBA_PLANE_FIELD GENMASK(PLANE_CW_SHIFT + PLANE_ADDR_WIDTH - 1U, PLANE_CW_SHIFT)
#define PBA_PAGE_FIELD  GENMASK(PBA_PAGE_SHIFT + PAGE_ADDR_WIDTH - 1U, PBA_PAGE_SHIFT)
#define PBA_BLOCK_FIELD GENMASK(PBA_BLOCK_SHIFT + BLOCK_ADDR_WIDTH - 1U, PBA_BLOCK_SHIFT)
#define PBA_LUN_FIELD   ((LUN_ADDR_WIDTH) == 0U ? 0UL : GENMASK(PBA_LUN_SHIFT + LUN_ADDR_WIDTH - 1U, PBA_LUN_SHIFT))
#define PBA_CE_FIELD    GENMASK(PBA_CE_SHIFT + PBA_CE_WIDTH - 1U, PBA_CE_SHIFT)
#define PBA_CH_FIELD    GENMASK(PBA_CH_SHIFT + PBA_CH_WIDTH - 1U, PBA_CH_SHIFT)

/* 表示链等价证明：已移位字段掩码 == 宽度掩码左移。 */
_Static_assert(PBA_CW_FIELD == (SSD_FIELD_MASK(CW_WIDTH) << PBA_CW_SHIFT), "PBA_CW_FIELD 与宽度掩码不同源");
_Static_assert(PBA_PLANE_FIELD == (SSD_FIELD_MASK(PLANE_ADDR_WIDTH) << PLANE_CW_SHIFT), "PBA_PLANE_FIELD 与宽度掩码不同源");
_Static_assert(PBA_PAGE_FIELD == (SSD_FIELD_MASK(PAGE_ADDR_WIDTH) << PBA_PAGE_SHIFT), "PBA_PAGE_FIELD 与宽度掩码不同源");
_Static_assert(PBA_BLOCK_FIELD == (SSD_FIELD_MASK(BLOCK_ADDR_WIDTH) << PBA_BLOCK_SHIFT), "PBA_BLOCK_FIELD 与宽度掩码不同源");
_Static_assert(PBA_LUN_FIELD == (SSD_FIELD_MASK(LUN_ADDR_WIDTH) << PBA_LUN_SHIFT), "PBA_LUN_FIELD 与宽度掩码不同源");
_Static_assert(PBA_CE_FIELD == (SSD_FIELD_MASK(PBA_CE_WIDTH) << PBA_CE_SHIFT), "PBA_CE_FIELD 与宽度掩码不同源");
_Static_assert(PBA_CH_FIELD == (SSD_FIELD_MASK(PBA_CH_WIDTH) << PBA_CH_SHIFT), "PBA_CH_FIELD 与宽度掩码不同源");

/* PBA 与 LBA 的 CW 低位必须同源：`pba_make` / `pba_to_cw` 按 PBA_CW_SHIFT 打包，
 * 而 `ftl_lba_cw` / `ftl_cw_bit` 假设 cw 在 LBA 的低 CW_WIDTH 位（bit 0 起）。
 * 两个常量分属不同头文件，改一处不会编译报错 ⇒ 地址静默错位（§3.2 的三类量之一）。 */
_Static_assert(PBA_CW_SHIFT == CW_WIDTH_SHIFT, "PBA 与 LBA 的 CW 低位必须同源（PBA_CW_SHIFT != CW_WIDTH_SHIFT）");

/* 无效 PBA 值。PBA 编码最多 26 bit，全 F 不可能是合法地址。 */
#define NAND_PBA_INVALID (0xFFFFFFFFU)

/* ── PBA 字段提取（直接按 PBA 位序取，不经 PAA）──
 *
 * 返回类型 = 字段的**自然宽度**：窄化在 getter 内完成一次，调用点不再逐个强转。 */

/**
 * @brief PBA → CH 号（字段自然宽度）
 *
 * @param pba 系统物理地址
 * @return CH 号（0..CH_NUM-1）
 */
static inline BYTE pba_to_ch(DWORD pba)
{
    return FIELD_GET(PBA_CH_FIELD, pba);
}

/**
 * @brief PBA → CE 号（字段自然宽度）
 *
 * @param pba 系统物理地址
 * @return CE 号（0..CE_NUM-1）
 */
static inline BYTE pba_to_ce(DWORD pba)
{
    return FIELD_GET(PBA_CE_FIELD, pba);
}

/**
 * @brief PBA → LUN 号（字段自然宽度）
 *
 * @param pba 系统物理地址
 * @return LUN 号（0..LUN_NUM-1；LUN_ADDR_WIDTH == 0 时恒 0）
 */
static inline BYTE pba_to_lun(DWORD pba)
{
    return FIELD_GET(PBA_LUN_FIELD, pba);
}

/**
 * @brief PBA → plane 内块号
 *
 * @param pba 系统物理地址
 * @return 块号（0..BLOCKS_PER_PLANE-1）
 */
static inline WORD pba_to_block(DWORD pba)
{
    return FIELD_GET(PBA_BLOCK_FIELD, pba);
}

/**
 * @brief PBA → 块内页号
 *
 * @param pba 系统物理地址
 * @return 页号（0..PAGES_PER_BLOCK-1）
 */
static inline BYTE pba_to_page(DWORD pba)
{
    return FIELD_GET(PBA_PAGE_FIELD, pba);
}

/**
 * @brief PBA → plane 号
 *
 * @param pba 系统物理地址
 * @return plane 号（0..PLANE_NUM-1）
 */
static inline BYTE pba_to_plane(DWORD pba)
{
    return FIELD_GET(PBA_PLANE_FIELD, pba);
}

/**
 * @brief PBA → 页内 CW 号
 *
 * @param pba 系统物理地址
 * @return CW 号（0..CW_NUM-1）
 */
static inline BYTE pba_to_cw(DWORD pba)
{
    return FIELD_GET(PBA_CW_FIELD, pba);
}

/* ── PBA 字段视图（4 字节位域，位序与 DWORD 一致）──
 *
 * 用途 = **具名构造 / 读取 FTL 地址**。FTL 层的地址只有 DWORD 一种表示；
 * nand_addr_s 不进入 FTL（只在 pba_to_paa() 这一个跨层转换器内部出现）。
 *
 * ⚠ 位域布局是 implementation-defined：本仓只跑 arm-none-eabi-gcc + 小端
 *   （config.mk 的 -mlittle-endian），该组合下位域自 LSB 起、按声明序分配 ⇒ 与
 *   PBA_*_SHIFT 一致。换编译器 / 大端即失效 ⇒ 由 pba_fields_layout_matches()
 *   在 ftl_init 里开机自检一次，不一致即断言，绝不静默算错地址。
 * ⚠ 只作**内存内视图**，不落介质 —— 介质一律写 DWORD 的裸 4 字节。
 * ⚠ LUN_ADDR_WIDTH == 0 时**不能**声明 `lun : 0`（C11 6.7.2.1p4 禁止零宽位域），
 *   故用 #if 隐去；此时 CE 恰好落在 LUN 本应在的位上（PBA_CE_SHIFT == PBA_LUN_SHIFT）。
 */
typedef struct NAND_PBA_FIELDS_S
{
    DWORD cw : CW_WIDTH;
    DWORD plane : PLANE_ADDR_WIDTH;
    DWORD page : PAGE_ADDR_WIDTH;
    DWORD block : BLOCK_ADDR_WIDTH;
#if (LUN_ADDR_WIDTH > 0U)
    DWORD lun : LUN_ADDR_WIDTH;
#endif
    DWORD ce : PBA_CE_WIDTH;
    DWORD ch : PBA_CH_WIDTH;
} nand_pba_fields_s;

_Static_assert(sizeof(nand_pba_fields_s) == sizeof(DWORD), "PBA 字段视图必须与 DWORD 同为 4 字节");

/* PBA 实际占用的低位位数 —— 屏蔽位域结构体尾部的填充位 */
#define PBA_USED_BITS (PBA_CH_SHIFT + PBA_CH_WIDTH)
#define PBA_USED_MASK SSD_FIELD_MASK(PBA_USED_BITS)

/* 维度必须装得进 PBA 位宽；PBA 本身必须装进 32 位（NAND_PBA_INVALID 才有空余）。 */
_Static_assert(CH_NUM <= (1U << PBA_CH_WIDTH), "CH_NUM 超出 PBA_CH_WIDTH");
_Static_assert(CE_NUM <= (1U << PBA_CE_WIDTH), "CE_NUM 超出 PBA_CE_WIDTH");
_Static_assert(PBA_USED_BITS <= 32U, "PBA 编码超出 32 位");

/**
 * @brief 具名构造：按 PBA 的字段序填一个 PBA 字（cw 缺省 0 = 页基址）。
 * **按 PBA_*_SHIFT 宏打包**，不依赖位域布局（尾部位恒 0，无填充位垃圾）。
 * 这是 FTL 层「手搭地址」的唯一入口——位域结构体不能在 LUN_ADDR_WIDTH == 0 时
 * 声明 lun 成员，故把那一处 #if 收敛在本函数里（PBA_LUN_FIELD 为 0 ⇒ lun 自然被忽略）。
 *
 * @param ch 通道号
 * @param ce 片选号
 * @param lun LUN 号（LUN_ADDR_WIDTH == 0 时被掩码忽略）
 * @param block plane 内块号
 * @param plane plane 号
 * @param page 块内页号
 * @param cw 页内 CW 号
 * @return 打包后的 PBA 字
 */
static inline DWORD pba_make(DWORD ch, DWORD ce, DWORD lun, DWORD block, DWORD plane, DWORD page, DWORD cw)
{
    DWORD pba = FIELD_PREP(PBA_CW_FIELD, cw);
    pba |= FIELD_PREP(PBA_PLANE_FIELD, plane);
    pba |= FIELD_PREP(PBA_PAGE_FIELD, page);
    pba |= FIELD_PREP(PBA_BLOCK_FIELD, block);
    pba |= FIELD_PREP(PBA_LUN_FIELD, lun);
    pba |= FIELD_PREP(PBA_CE_FIELD, ce);
    pba |= FIELD_PREP(PBA_CH_FIELD, ch);

    return pba;
}

/**
 * @brief 字段视图 → PBA 字（值语义，pba_fields 的逆）
 *
 * @param f PBA 字段视图
 * @return 打包后的 PBA 字
 */
static inline DWORD pba_pack(nand_pba_fields_s f)
{
#if (LUN_ADDR_WIDTH > 0U)
    return pba_make(f.ch, f.ce, f.lun, f.block, f.plane, f.page, f.cw);
#else
    return pba_make(f.ch, f.ce, 0U, f.block, f.plane, f.page, f.cw);
#endif
}

/**
 * @brief PBA 字 → 字段视图（值语义）。逐字段走 pba_to_*（编译期可证的解码路径）。
 *
 * @param pba 系统物理地址
 * @return 解出的字段视图
 */
static inline nand_pba_fields_s pba_fields(DWORD pba)
{
    nand_pba_fields_s f;

    f.cw    = pba_to_cw(pba);
    f.plane = pba_to_plane(pba);
    f.page  = pba_to_page(pba);
    f.block = pba_to_block(pba);
    f.ce    = pba_to_ce(pba);
    f.ch    = pba_to_ch(pba);
#if (LUN_ADDR_WIDTH > 0U)
    f.lun = pba_to_lun(pba);
#endif

    return f;
}

/**
 * @brief 位域视图布局自检（开机一次，见 ftl_init）
 *
 * 位域布局 implementation-defined ⇒ **无法**用 _Static_assert 证明：复合字面量的
 * union 读不是 C11 整型常量表达式，GCC 报 "expression in static assertion is not
 * constant"（实测）。退化为运行期一次性校验：逐字段置单比特，双关读出的字必须等于
 * 该字段在 PBA_*_SHIFT 上的单比特值。
 *
 * 值语义（pba_pack / pba_fields）本身**不依赖**本结论 —— 它们走宏。本检查保证的是
 * **强转可用**：`*(DWORD *)&fields` 与 pba_pack(fields) 同值。
 *
 * @return true = 布局与 PBA_*_SHIFT 一致
 *         false = 不一致（调用者应断言）
 */
static inline BOOL pba_fields_layout_matches(void)
{
    union
    {
        nand_pba_fields_s f;
        DWORD             u;
    } v;
    BYTE ok = 1U;

    v.u       = 0U;
    v.f.cw    = 1U;
    ok        = (ok & ((v.u & PBA_USED_MASK) == (1U << PBA_CW_SHIFT)));
    v.u       = 0U;
    v.f.plane = 1U;
    ok        = (ok & ((v.u & PBA_USED_MASK) == (1U << PLANE_CW_SHIFT)));
    v.u       = 0U;
    v.f.page  = 1U;
    ok        = (ok & ((v.u & PBA_USED_MASK) == (1U << PBA_PAGE_SHIFT)));
    v.u       = 0U;
    v.f.block = 1U;
    ok        = (ok & ((v.u & PBA_USED_MASK) == (1U << PBA_BLOCK_SHIFT)));
    v.u       = 0U;
    v.f.ce    = 1U;
    ok        = (ok & ((v.u & PBA_USED_MASK) == (1U << PBA_CE_SHIFT)));
    v.u       = 0U;
    v.f.ch    = 1U;
    ok        = (ok & ((v.u & PBA_USED_MASK) == (1U << PBA_CH_SHIFT)));
#if (LUN_ADDR_WIDTH > 0U)
    v.u     = 0U;
    v.f.lun = 1U;
    ok      = (ok & ((v.u & PBA_USED_MASK) == (1U << PBA_LUN_SHIFT)));
#endif

    /* 值语义往返（走宏，与位域布局无关）：pba_pack(pba_fields(p)) == p。
     * 用 PBA_USED_MASK 而不是固定 0x00FFFFFF：LUN 位宽变化后仍覆盖全部字段。 */
    ok = (ok & (pba_pack(pba_fields(PBA_USED_MASK)) == PBA_USED_MASK));

    return ok;
}

/**
 * @brief 从 PBA 提取芯片内地址（PAA）。两套位序不同 ⇒ **真正的字段重排**，不是掩码截取。
 *
 * @param pba 系统物理地址
 * @return 芯片内地址（ch/ce 置 0，由调用者在 PAA→PBA 侧补回）
 */
static inline DWORD pba_to_paa(DWORD pba)
{
    nand_addr_s addr;

    addr.ch    = 0U;
    addr.ce    = 0U;
    addr.lun   = pba_to_lun(pba);
    addr.block = pba_to_block(pba);
    addr.plane = pba_to_plane(pba);
    addr.page  = pba_to_page(pba);
    addr.cw    = pba_to_cw(pba);
    return paa_from_addr(&addr);
}

/* ── 便利构造 ── */

/**
 * @brief 从芯片内地址 PAA + CH/CE 构造 PBA（字段重排，pba_to_paa 的逆）。
 * 仅作为跨层桥接：PAA 从 FC 侧回来时用它还原 PBA（见 ftl_fc_interface.h 的 ftl_cmd_pba）。
 *
 * @param ch 通道号（PAA 不携带，由调用者提供）
 * @param ce 片选号（PAA 不携带，由调用者提供）
 * @param paa 芯片内地址
 * @return 系统物理地址
 */
static inline DWORD paa_to_pba(DWORD ch, DWORD ce, DWORD paa)
{
    return pba_make(ch, ce, paa_to_lun(paa), paa_to_block(paa), paa_to_plane(paa), paa_to_page(paa), paa_to_cw(paa));
}

/**
 * @brief 取 PBA 的**页**（CW 位清零）——同一物理页的 4 个 CW 共享它
 *
 * @param pba 系统物理地址
 * @return 页地址（CW 字段为 0）
 */
static inline DWORD pba_page(DWORD pba)
{
    const DWORD page = pba & ~PBA_CW_FIELD;

    return page;
}

/**
 * @brief 同 page 内换 CW
 *
 * @param pba 系统物理地址
 * @param cw 新 CW 号
 * @return 替换 CW 字段后的 PBA
 */
static inline DWORD pba_with_cw(DWORD pba, DWORD cw)
{
    const DWORD updated = (pba & ~PBA_CW_FIELD) | FIELD_PREP(PBA_CW_FIELD, cw);

    return updated;
}

/**
 * @brief 替换 PBA 的页字段（直接按 PBA 移位，不经 PAA 往返）
 *
 * @param pba 系统物理地址
 * @param page 新页号
 * @return 替换页字段后的 PBA
 */
static inline DWORD pba_with_page(DWORD pba, DWORD page)
{
    const DWORD updated = (pba & ~PBA_PAGE_FIELD) | FIELD_PREP(PBA_PAGE_FIELD, page);

    return updated;
}

/**
 * @brief 替换 PBA 的 plane 字段。
 *
 * @param pba   物理地址。
 * @param plane 目标 plane 号。
 *
 * @return 替换后的 PBA。
 */
static inline DWORD pba_with_plane(DWORD pba, DWORD plane)
{
    const DWORD updated = (pba & ~PBA_PLANE_FIELD) | FIELD_PREP(PBA_PLANE_FIELD, plane);

    return updated;
}

/**
 * @brief 替换 PBA 的 block 字段。
 *
 * @param pba   物理地址。
 * @param block 目标 plane 内块号。
 *
 * @return 替换后的 PBA。
 */
static inline DWORD pba_with_block(DWORD pba, DWORD block)
{
    const DWORD updated = (pba & ~PBA_BLOCK_FIELD) | FIELD_PREP(PBA_BLOCK_FIELD, block);

    return updated;
}

/**
 * @brief 替换 PBA 的 LUN 字段。
 *
 * @param pba 物理地址。
 * @param lun 目标 LUN 号。
 *
 * @return 替换后的 PBA。
 */
static inline DWORD pba_with_lun(DWORD pba, DWORD lun)
{
    const DWORD updated = (pba & ~PBA_LUN_FIELD) | FIELD_PREP(PBA_LUN_FIELD, lun);

    return updated;
}

/**
 * @brief 替换 PBA 的 CH 字段。
 *
 * @param pba 物理地址。
 * @param ch  目标通道号。
 *
 * @return 替换后的 PBA。
 */
static inline DWORD pba_with_ch(DWORD pba, DWORD ch)
{
    const DWORD updated = (pba & ~PBA_CH_FIELD) | FIELD_PREP(PBA_CH_FIELD, ch);

    return updated;
}

/**
 * @brief 替换 PBA 的 CE 字段。
 *
 * @param pba 物理地址。
 * @param ce  目标片选号。
 *
 * @return 替换后的 PBA。
 */
static inline DWORD pba_with_ce(DWORD pba, DWORD ce)
{
    const DWORD updated = (pba & ~PBA_CE_FIELD) | FIELD_PREP(PBA_CE_FIELD, ce);

    return updated;
}

/* ── 比较与校验 ── */

/**
 * @brief 是否同 Page（无视 CW）
 *
 * @param a PBA
 * @param b PBA
 * @return true = 两 PBA 的页地址相同
 */
static inline BOOL pba_same_page(DWORD a, DWORD b)
{
    const BOOL same = (pba_page(a) == pba_page(b));

    return same;
}

/**
 * @brief 各字段是否在芯片规格范围内
 *
 * @param pba 系统物理地址
 * @return true = 各字段均小于对应规格上限
 */
static inline BOOL pba_is_valid(DWORD pba)
{
    const BOOL page_ok  = (pba_to_page(pba) < PAGES_PER_BLOCK);
    const BOOL plane_ok = (pba_to_plane(pba) < PLANE_NUM);
    const BOOL block_ok = (pba_to_block(pba) < BLOCKS_PER_PLANE);
    const BOOL lun_ok   = (pba_to_lun(pba) < LUN_NUM);
    const BOOL cw_ok    = (pba_to_cw(pba) < CW_NUM);
    const BOOL ch_ok    = (pba_to_ch(pba) < CH_NUM);
    const BOOL ce_ok    = (pba_to_ce(pba) < CE_NUM);
    const BOOL valid    = page_ok && plane_ok && block_ok && lun_ok && cw_ok && ch_ok && ce_ok;

    return valid;
}

/* ══════════════════════════════════════════════════════════════════
 * §三.3 CW 段位图
 * ══════════════════════════════════════════════════════════════════ */

/**
 * @brief 单 plane 段内、CW [cw_lo, cw_hi] 的 flat 位图（段起点由调用者左移）
 *
 * @param cw_lo 段内起始 CW（含）
 * @param cw_hi 段内结束 CW（含）
 * @return 段内位图；调用者按 plane*CW_NUM 左移得到 flat 位图
 */
static inline DWORD ftl_cw_span_mask(BYTE cw_lo, BYTE cw_hi)
{
    const DWORD hi_mask = (1U << (cw_hi + 1U)) - 1U;
    const DWORD lo_mask = (1U << cw_lo) - 1U;
    const DWORD span    = hi_mask & ~lo_mask;

    return span;
}

/**
 * @brief 单个 plane 的全 CW 掩码（已左移到该 plane 的段）。
 * 一位一段：plane p 占 bit [p*CW_NUM, (p+1)*CW_NUM)——见 §三.3 的 flat 编号约定。
 *
 * @param plane plane 号
 * @return flat 位图（该 plane 的全部 CW 位）
 */
static inline DWORD ftl_cw_plane_mask(BYTE plane)
{
    const DWORD plane_mask = ftl_cw_span_mask(0U, CW_NUM - 1U) << (plane * CW_NUM);

    return plane_mask;
}

/**
 * @brief 单 plane 内单个 CW 的 flat 位（已左移到该 plane 的段）。
 * ⚠ flat 是**绝对**编号：plane 1 的 CW0 是 bit CW_NUM，不是 bit 0。
 * 所有 CW 位图（含逐 plane 保存的 `mig_handle_s.cw_bitmap[]`）都用本函数构造，
 * 避免同一份位图出现「绝对位置、相对位判」两种写法。
 *
 * @param plane plane 号。
 * @param cw    plane 内 CW 号。
 *
 * @return flat 位。
 */
static inline DWORD ftl_cw_bit(BYTE plane, BYTE cw)
{
    const DWORD bit = BIT(plane * CW_NUM + cw);

    return bit;
}

/**
 * @brief 位图覆盖了几个 plane（= 本命令的 multi-plane 数；全空 → 0，调用者自判非法）。
 * ⚠ 界走 PLANE_NUM（几何常量），与 fc_command_plane_span 的上界同源。
 *
 * @param bitmap flat CW 位图。
 *
 * @return 覆盖的 plane 数。
 */
static inline BYTE ftl_cw_bitmap_plane_count(DWORD bitmap)
{
    BYTE plane;
    BYTE n = 0U;

    for (plane = 0U; plane < PLANE_NUM; plane++)
    {
        if ((bitmap & ftl_cw_plane_mask(plane)) != 0U)
        {
            n++;
        }
    }
    return n;
}

/**
 * @brief 位图的置位数（= 本页实际 CW 数，即 n_cw）。只看前 FTL_LBA_PER_PAIR 位——
 * 那是一页的总 CW 数，段外的高位不参与。
 *
 * @param bitmap flat CW 位图。
 *
 * @return 置位数（CW 数）。
 */
static inline BYTE ftl_cw_bitmap_popcount(DWORD bitmap)
{
    return hweight32(bitmap & SSD_FIELD_MASK(FTL_LBA_PER_PAIR));
}

#endif /* FTL_CONFIG_H */
