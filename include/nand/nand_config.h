#ifndef NAND_CONFIG_H
#define NAND_CONFIG_H

#include "bit_ops.h"
#include "ssd_types.h" /* BYTE/WORD/DWORD/QWORD */

#include <stdint.h>

/*
 * nand_config.h — NAND 通用层：器件选择 + FC/FTL 软件地址布局
 *
 * 本文件只放**器件无关**的软件布局：
 *   - 按 makefile 的 NAND_DEVICE 宏选择器件头（几何/拓扑/位宽/行编码/ID）
 *   - CW 布局（CW_NUM / CW_SIZE / PAGE_BUFFER_SIZE / NAND_PLANE_MAX）
 *   - LUN 位宽推导 + PAA 打包布局（[CW][PAGE][PLANE][BLOCK][LUN]）
 *   - nand_addr_s 与 PAA 访问器 / 替换函数
 *   - LBA/PBA 共用的低位编码 [plane:1][cw:2]
 *   - 上电扫描 target 结果（nand_target_info_s）
 *
 * 器件事实（PAGE_SIZE / PAGES_PER_BLOCK / PLANE_NUM / LUN_NUM / 地址位宽 /
 * NAND_PAA_TO_ROW / FMC / ID）在 `nand/devices/<family>.h`，由宏选择。
 * 板级容量（CH_NUM / CE_NUM）不在器件头里，见下面「板级物理容量」段：
 *
 *     make NAND_DEVICE=MT29F___G08A      # 默认
 *
 * 将来加器件：在 devices/ 下新增器件头，并在下面加一个 #elif 分支。
 *
 * ⚠ 系统物理地址 PBA（DWORD）不在这里——它含 CH/CE 拓扑、位序按 LBA 排、
 *   是 FTL 的地址货币（`pba_to_paa()` 一次转出 PAA 才跨进 FC），整体在
 *   **ftl/ftl_config.h §三**。
 */

#if defined(NAND_DEVICE_MT29F___G08A)
#    include "mt29f___g08a.h"
#else
#    error "NAND device not selected: make NAND_DEVICE=<family>"
#endif

/* ══════════════════════════════════════════════════════════════
 * 板级物理容量（数组上界；不是器件几何）
 *
 * CH_NUM / CE_NUM 是**板卡接线**属性：几个 NAND 通道、每通道几个片选。
 * 它们不能从 NAND 器件头推出——同一颗芯片可以接 1 条或多条通道。
 * 实际存在多少 target 由 FC 初始化阶段的上电 target 扫描决定。
 *
 * LUN_NUM 来自器件头（器件属性）；运行时实际 LUN 数由 ONFI
 * 参数页 logical_units 给出，并逐 LUN 用 78h 探测确认。
 * 构建时可用 -DNAND_BOARD_CH_NUM=... / -DNAND_BOARD_CE_NUM=... 覆盖。
 * ══════════════════════════════════════════════════════════════ */
#ifndef NAND_BOARD_CH_NUM
#    define NAND_BOARD_CH_NUM (1U)
#endif
#ifndef NAND_BOARD_CE_NUM
#    define NAND_BOARD_CE_NUM (1U)
#endif

#define CH_NUM NAND_BOARD_CH_NUM
#define CE_NUM NAND_BOARD_CE_NUM

_Static_assert(CH_NUM >= 1U, "板级通道数至少为 1");
_Static_assert(CE_NUM >= 1U, "板级片选数至少为 1");

/* 板上实际 target 数的**编译期上界**（板卡接线事实，不是 CH×CE 矩形）。
 * 稀疏板卡（如 8 通道只装 2 个 target）必须用 -DNAND_BOARD_TARGET_MAX 收紧，
 * 否则每 target 的常驻对象会按矩形上限分配（L2P cache 每份约 200 KiB）。
 * 运行期"实际存在"仍由扫描结果决定，恒 <= 本上界。 */
#ifndef NAND_BOARD_TARGET_MAX
#    define NAND_BOARD_TARGET_MAX (CH_NUM * CE_NUM)
#endif
_Static_assert(NAND_BOARD_TARGET_MAX >= 1U, "板上至少有一个 target");
_Static_assert(NAND_BOARD_TARGET_MAX <= (CH_NUM * CE_NUM), "target 上界不得超过接线矩形");

/* ══════════════════════════════════════════════════════════════
 * 一、位宽推导与软件布局
 * ══════════════════════════════════════════════════════════════ */

/* LUN 位宽：由器件头的 LUN_NUM 推导（ceil-log2，最多 6 bit）。
 * LUN_NUM 是 2 的幂时恰好相等；非 2 的幂时上位补零（值域仍由
 * paa_is_valid_* 检查）。 */
#if LUN_NUM <= 1
#    define LUN_ADDR_WIDTH (0U)
#elif LUN_NUM <= 2
#    define LUN_ADDR_WIDTH (1U)
#elif LUN_NUM <= 4
#    define LUN_ADDR_WIDTH (2U)
#elif LUN_NUM <= 8
#    define LUN_ADDR_WIDTH (3U)
#elif LUN_NUM <= 16
#    define LUN_ADDR_WIDTH (4U)
#elif LUN_NUM <= 32
#    define LUN_ADDR_WIDTH (5U)
#elif LUN_NUM <= 64
#    define LUN_ADDR_WIDTH (6U)
#else
#    error "LUN_NUM > 64 is not supported by 3-byte row address"
#endif

/* CW 布局（FC 层软件选择，不是器件几何）：每页 4 个 CW，码字 528B。
 * 528 = [META:4][CRC:4][USER:512][ECC:8]，布局见 include/fc/fc_interface.h。 */
#define CW_NUM   (4U)
#define CW_WIDTH (2U) /* 4 个 codeword ⇒ 2 bit 编号 */
#define CW_SIZE  (PAGE_SIZE / CW_NUM)

/* 通道页缓冲大小：单 plane 操作只用 PAGE_SIZE，多 plane 操作需要 PLANE_NUM 倍。 */
#define PAGE_BUFFER_SIZE (PAGE_SIZE * PLANE_NUM)

/* NAND per-LUN 命令 FIFO 深度（dispatch 层）：每槽一条命令。
 * FTL cache batch 的批次上限按它派生（cache_batch.h），不要另写 4。 */
#define NAND_DISPATCH_CHAIN_DEPTH (4U)

/* 行地址数组深度（nand_cmd_req_s.row[] 的长度）。与 PLANE_NUM 是两个独立维度：
 *   PLANE_NUM      —— 当前器件实际 plane 数，是数据模型的"宽度"，
 *                     牵动 CW_TOTAL_MAX / PAGE_BUFFER_SIZE / plane_paa 的长度 /
 *                     FTL 的 valid_map[] 与 plane_blocks[]。
 *   NAND_PLANE_MAX —— 行地址数组的静态预留深度，只影响 row[] 的容量。
 * ⚠ 改 plane 数时两处都要动，别只改一个。
 * ⚠ 当前 NAND_PLANE_MAX(4) > PLANE_NUM(2)，row[2..3] 是未用槽位
 *   （request 包装按 NAND_PLANE_MAX 整体拷贝）。
 * ⚠ 深度 4 覆盖不了 6Plane NAND。 */
#define NAND_PLANE_MAX (4U)

/* 多 plane 操作时 CW 总数上限 = max plane × CW per plane */
#define CW_TOTAL_MAX (CW_NUM * PLANE_NUM)

/* flat CW 编号的无效哨兵：n = plane*CW_NUM + cw ∈ [0, CW_TOTAL_MAX)。
 * 用于「没有失败 CW」这类 per-CW 结果字段；与 descriptor/command 的 0xFFFF
 * 哨兵语义不同（C11），故独立命名。 */
#define NAND_CW_INVALID ((WORD)CW_TOTAL_MAX)

/* ══════════════════════════════════════════════════════════════
 * 二、PAA 打包布局（低位优先）
 *
 * [CW][PAGE][PLANE][BLOCK][LUN]
 *
 * 注意：这是 FC/FTL 的逻辑地址编码，不是 NAND 行地址的原始排列。
 * NAND 行地址由器件头提供的 NAND_PAA_TO_ROW() 重新编码（MT29F 的 BA/PA 规则）。
 *
 * ⚠ PBA 与 LBA **不跟这套位序**（plane 在 page 之上），而是另立一套
 *   [CW][PLANE][PAGE][BLOCK][LUN][CE][CH] —— 见 ftl/ftl_config.h §三。
 *   本段（PAA）一个字节都不要动：它的位序由器件地址映射规则决定。
 * ══════════════════════════════════════════════════════════════ */

#define CW_WIDTH_SHIFT  (0U)
#define PAA_PAGE_SHIFT  (CW_WIDTH_SHIFT + CW_WIDTH)
#define PAA_PLANE_SHIFT (PAA_PAGE_SHIFT + PAGE_ADDR_WIDTH)
#define PAA_BLOCK_SHIFT (PAA_PLANE_SHIFT + PLANE_ADDR_WIDTH)
#define PAA_LUN_SHIFT   (PAA_BLOCK_SHIFT + BLOCK_ADDR_WIDTH)

#include "field_mask.h"

/* NAND 层保留既有名字；唯一定义已下沉 common/field_mask.h（BIT-01）。 */
#define NAND_FIELD_MASK(width) SSD_FIELD_MASK(width)

/* PAA 字段掩码（已移位；FIELD_GET / FIELD_PREP 的唯一掩码来源）。
 * 与宽度掩码 NAND_FIELD_MASK 不是同一坐标：后者只用于值截断。 */
#define PAA_CW_FIELD    GENMASK(CW_WIDTH_SHIFT + CW_WIDTH - 1U, CW_WIDTH_SHIFT)
#define PAA_PAGE_FIELD  GENMASK(PAA_PAGE_SHIFT + PAGE_ADDR_WIDTH - 1U, PAA_PAGE_SHIFT)
#define PAA_PLANE_FIELD GENMASK(PAA_PLANE_SHIFT + PLANE_ADDR_WIDTH - 1U, PAA_PLANE_SHIFT)
#define PAA_BLOCK_FIELD GENMASK(PAA_BLOCK_SHIFT + BLOCK_ADDR_WIDTH - 1U, PAA_BLOCK_SHIFT)
#define PAA_LUN_FIELD   ((LUN_ADDR_WIDTH) == 0U ? 0UL : GENMASK(PAA_LUN_SHIFT + LUN_ADDR_WIDTH - 1U, PAA_LUN_SHIFT))

/* 表示链等价证明：已移位字段掩码 == 宽度掩码左移。 */
_Static_assert(PAA_CW_FIELD == (NAND_FIELD_MASK(CW_WIDTH) << CW_WIDTH_SHIFT), "PAA_CW_FIELD 与宽度掩码不同源");
_Static_assert(PAA_PAGE_FIELD == (NAND_FIELD_MASK(PAGE_ADDR_WIDTH) << PAA_PAGE_SHIFT), "PAA_PAGE_FIELD 与宽度掩码不同源");
_Static_assert(PAA_PLANE_FIELD == (NAND_FIELD_MASK(PLANE_ADDR_WIDTH) << PAA_PLANE_SHIFT), "PAA_PLANE_FIELD 与宽度掩码不同源");
_Static_assert(PAA_BLOCK_FIELD == (NAND_FIELD_MASK(BLOCK_ADDR_WIDTH) << PAA_BLOCK_SHIFT), "PAA_BLOCK_FIELD 与宽度掩码不同源");
_Static_assert(PAA_LUN_FIELD == (NAND_FIELD_MASK(LUN_ADDR_WIDTH) << PAA_LUN_SHIFT), "PAA_LUN_FIELD 与宽度掩码不同源");

/* ── 编译期自检（器件事实 ↔ 软件布局）── */
_Static_assert((1U << LUN_ADDR_WIDTH) >= LUN_NUM, "LUN_ADDR_WIDTH 覆盖不了 LUN_NUM");
_Static_assert(PAGE_ADDR_WIDTH + PLANE_ADDR_WIDTH + BLOCK_ADDR_WIDTH + LUN_ADDR_WIDTH <= 24U, "行地址超过 3 字节：ROW_0..2 只发 3 个行周期");
_Static_assert(PAA_LUN_SHIFT + LUN_ADDR_WIDTH <= 32U, "PAA 超出 32 位");
_Static_assert(PAGE_MAIN_SIZE + PAGE_SPARE_SIZE == PAGE_SIZE, "主区 + 备区 != PAGE_SIZE");
_Static_assert((1U << CW_WIDTH) == CW_NUM, "CW_WIDTH 与 CW_NUM 不一致");

/* NAND 地址周期数（供开机与 ONFI 参数页的 addrcyc 比对）：
 *   列地址 = 页内字节偏移的宽度，PAGE_SIZE=2112 ⇒ 12 bit ⇒ 2 字节；
 *   行地址 = page + plane + block + lun 的位宽，18 bit ⇒ 3 字节。
 * H4：这里的推导只依赖器件头给的几何/位宽宏。 */
#define NAND_COLUMN_ADDR_CYCLES ((PAGE_SIZE <= 256U) ? 1U : ((PAGE_SIZE <= 65536U) ? 2U : 3U))
#define NAND_ROW_ADDR_BITS      (PAGE_ADDR_WIDTH + PLANE_ADDR_WIDTH + BLOCK_ADDR_WIDTH + LUN_ADDR_WIDTH)
#define NAND_ROW_ADDR_CYCLES    ((NAND_ROW_ADDR_BITS + 7U) / 8U)

/* ══════════════════════════════════════════════════════════════
 * nand_addr_s — 展开式地址（具名字段）
 *
 * 三套打包地址（PAA / PBA / LBA）都以它为**唯一的展开/打包载体**：
 *   paa_from_addr() / addr_from_paa()      展开 ↔ PAA（本文件）
 *   pba_pack() / pba_fields()              展开 ↔ PBA（FTL 层 ftl_config.h）
 *
 * LBA 不经过本结构体：它按 [plane:1][cw:2][page...] 的低位约定直接编码（见 lba_to_meta）。
 *
 * 为什么用具名字段而不是位置形参：三个打包地址的字段都是同型小整数，
 * 位置形参写反了**依然编译通过、依然落在合法值域内**（page<64、plane<2、
 * block<2048 全都成立）⇒ 静默算出错地址。具名字段把这类错误变成编译错误。
 *
 * 为什么定义在此处（而非文件末尾）：paa_from_addr() 定义在 PAA 段内。
 *
 * 为什么用普通字段而不是位域：① 访问更快；② C 编译器无位域可移植性问题
 * （设计原则见 include/ftl/ftl_type.h）；③ 本构建 LUN_ADDR_WIDTH == 0，
 * 而 C11 6.7.2.1p4 规定 0 宽位域不得有声明符 ⇒ 具名 `lun : 0` 直接编译不过。
 * ══════════════════════════════════════════════════════════════ */

typedef struct NAND_ADDRESS_S
{
    BYTE ch;    /* Channel */
    BYTE ce;    /* Chip Enable */
    BYTE lun;   /* LUN (Die) */
    WORD block; /* Block number (0..2047) */
    BYTE plane; /* Plane (0/1) */
    BYTE page;  /* Page in block (0..63) */
    BYTE cw;    /* Code Word 号（0..CW_NUM-1；0 = CW0，不是“全部”） */
} nand_addr_s;

/**
 * @brief PAA → page 号（字段自然宽度，与 nand_addr_s.page 一致）
 *
 * @param paa 芯片内物理地址（PAA）
 * @return page 号（0..PAGES_PER_BLOCK-1）
 */
static inline BYTE paa_to_page(DWORD paa)
{
    return FIELD_GET(PAA_PAGE_FIELD, paa);
}

/**
 * @brief PAA → plane 号（字段自然宽度，与 nand_addr_s.plane 一致）
 *
 * @param paa 芯片内物理地址（PAA）
 * @return plane 号（0..PLANE_NUM-1）
 */
static inline BYTE paa_to_plane(DWORD paa)
{
    return FIELD_GET(PAA_PLANE_FIELD, paa);
}

/**
 * @brief PAA → plane 内块号（字段自然宽度，与 nand_addr_s.block 一致）
 *
 * @param paa 芯片内物理地址（PAA）
 * @return 块号（0..BLOCKS_PER_PLANE-1）
 */
static inline WORD paa_to_block(DWORD paa)
{
    return FIELD_GET(PAA_BLOCK_FIELD, paa);
}

/**
 * @brief PAA → LUN 号（字段自然宽度，与 nand_addr_s.lun 一致）
 *
 * @param paa 芯片内物理地址（PAA）
 * @return LUN 号（0..LUN_NUM-1）
 */
static inline BYTE paa_to_lun(DWORD paa)
{
    return FIELD_GET(PAA_LUN_FIELD, paa);
}

/**
 * @brief 由展开地址构造 PAA（芯片内地址）。
 * @param addr 展开地址；各字段须已在芯片规格范围内。
 * @return 打包后的 PAA。
 * @note PAA 不含 CH/CE —— 片选是命令级信息，不属于芯片内地址，
 *       故本函数**忽略 addr->ch / addr->ce**。
 */
static inline DWORD paa_from_addr(const nand_addr_s *addr)
{
    DWORD paa = FIELD_PREP(PAA_CW_FIELD, addr->cw);
    paa |= FIELD_PREP(PAA_PAGE_FIELD, addr->page);
    paa |= FIELD_PREP(PAA_PLANE_FIELD, addr->plane);
    paa |= FIELD_PREP(PAA_BLOCK_FIELD, addr->block);
    paa |= FIELD_PREP(PAA_LUN_FIELD, addr->lun);

    return paa;
}

/**
 * @brief 展开地址的各字段是否在芯片规格范围内（nand_addr_s 版本）。
 * @param addr 待检查的展开地址。
 * @return 全部字段合法时非 0。
 * @note 打包版本见下方 paa_is_valid_paa()。
 */
static inline BYTE paa_is_valid_addr(const nand_addr_s *addr)
{
    const BOOL page_ok  = (addr->page < PAGES_PER_BLOCK);
    const BOOL plane_ok = (addr->plane < PLANE_NUM);
    const BOOL block_ok = (addr->block < BLOCKS_PER_PLANE);
    const BOOL lun_ok   = (addr->lun < LUN_NUM);
    const BOOL cw_ok    = (addr->cw < CW_NUM);
    const BOOL valid    = page_ok && plane_ok && block_ok && lun_ok && cw_ok;

    return valid;
}

/**
 * @brief PAA → 芯片行地址。
 * @param paa 芯片内物理地址。
 * @return 行地址；具体编码由器件头提供（NAND_PAA_TO_ROW）。
 */
static inline DWORD paa_to_nand_row(DWORD paa)
{
    return NAND_PAA_TO_ROW(paa);
}

/**
 * @brief PAA → CW 号（字段自然宽度，与 nand_addr_s.cw 一致）
 *
 * @param paa 芯片内物理地址（PAA）
 * @return CW 号（0..CW_NUM-1）
 */
static inline BYTE paa_to_cw(DWORD paa)
{
    return FIELD_GET(PAA_CW_FIELD, paa);
}

/* ── PAA 便利函数 ── */

/**
 * @brief Page 基址（CW=0，页级操作基址）。
 * @param paa 芯片内物理地址。
 * @return 清掉 CW 字段后的 PAA。
 */
static inline DWORD paa_page_base(DWORD paa)
{
    const DWORD base = paa & ~PAA_CW_FIELD;

    return base;
}

/**
 * @brief 同 page 内换 CW。
 * @param paa 芯片内物理地址。
 * @param cw  目标 CW 号（按 CW 宽度截断）。
 * @return 仅 CW 字段被替换的 PAA。
 */
static inline DWORD paa_with_cw(DWORD paa, DWORD cw)
{
    const DWORD updated = (paa & ~PAA_CW_FIELD) | FIELD_PREP(PAA_CW_FIELD, cw);

    return updated;
}

/**
 * @brief 两个 PAA 是否在同一 page（无视 CW）。
 * @param a 第一个 PAA。
 * @param b 第二个 PAA。
 * @return 同 page 时非 0。
 */
static inline BYTE paa_same_page(DWORD a, DWORD b)
{
    const BOOL same = (paa_page_base(a) == paa_page_base(b));

    return same;
}

/**
 * @brief 各字段是否在芯片规格范围内（DWORD 版本）。
 * @param paa 打包后的 PAA。
 * @return 全部字段合法时非 0。
 */
static inline BYTE paa_is_valid_paa(DWORD paa)
{
    const BOOL page_ok  = (paa_to_page(paa) < PAGES_PER_BLOCK);
    const BOOL plane_ok = (paa_to_plane(paa) < PLANE_NUM);
    const BOOL block_ok = (paa_to_block(paa) < BLOCKS_PER_PLANE);
    const BOOL lun_ok   = (paa_to_lun(paa) < LUN_NUM);
    const BOOL cw_ok    = (paa_to_cw(paa) < CW_NUM);
    const BOOL valid    = page_ok && plane_ok && block_ok && lun_ok && cw_ok;

    return valid;
}

/* ── PAA 替换字段 ── */

/**
 * @brief 替换 PAA 的 page 字段。
 * @param paa  芯片内物理地址。
 * @param page 新 page 号（按 page 宽度截断）。
 * @return 仅 page 字段被替换的 PAA。
 */
static inline DWORD paa_with_page(DWORD paa, DWORD page)
{
    const DWORD updated = (paa & ~PAA_PAGE_FIELD) | FIELD_PREP(PAA_PAGE_FIELD, page);

    return updated;
}

/**
 * @brief 替换 PAA 的 plane 字段。
 * @param paa   芯片内物理地址。
 * @param plane 新 plane 号（按 plane 宽度截断）。
 * @return 仅 plane 字段被替换的 PAA。
 */
static inline DWORD paa_with_plane(DWORD paa, DWORD plane)
{
    const DWORD updated = (paa & ~PAA_PLANE_FIELD) | FIELD_PREP(PAA_PLANE_FIELD, plane);

    return updated;
}

/**
 * @brief 替换 PAA 的 block 字段。
 * @param paa   芯片内物理地址。
 * @param block 新块号（按 block 宽度截断）。
 * @return 仅 block 字段被替换的 PAA。
 */
static inline DWORD paa_with_block(DWORD paa, DWORD block)
{
    const DWORD updated = (paa & ~PAA_BLOCK_FIELD) | FIELD_PREP(PAA_BLOCK_FIELD, block);

    return updated;
}

/**
 * @brief 替换 PAA 的 LUN 字段。
 * @param paa 芯片内物理地址。
 * @param lun 新 LUN 号（按 LUN 宽度截断）。
 * @return 仅 LUN 字段被替换的 PAA。
 */
static inline DWORD paa_with_lun(DWORD paa, DWORD lun)
{
    const DWORD updated = (paa & ~PAA_LUN_FIELD) | FIELD_PREP(PAA_LUN_FIELD, lun);

    return updated;
}

/* ══════════════════════════════════════════════════════════════
 * 共享低位编码 —— LBA 与 PBA 的 [plane:1][cw:2]
 *
 * LBA 与 PBA 的低 3 位是**同一套编码**：低 2 位 = cw，bit 2 = plane。
 *   PBA 侧：pba_to_plane() / pba_to_cw() 取的就是这两位；
 *   LBA 侧：页内位置（plane 位在 bit CW_WIDTH，见 ftl_config.h §三）。
 * FC 侧铸命令的 desc->meta 也用这两位（fc_interface.h / fc_data_path.c），
 * 所以**本段留在 NAND 层**，不随 PBA 搬走。
 * ══════════════════════════════════════════════════════════════ */

/* plane 在 [plane:1][cw:2] 中的移位（= cw 位宽）。名字中性：LBA 侧同样适用。 */
#define PLANE_CW_SHIFT (CW_WIDTH)

/* LBA 与 PBA 共用的低位掩码：[plane:1][cw:2]。
 *
 *   const DWORD plane_cw = (plane << PLANE_CW_SHIFT) | cw;
 *   desc->paa  = pba_to_paa((row_pba     & ~PLANE_CW_MASK) | plane_cw);
 *   desc->meta =            (command->meta & ~PLANE_CW_MASK) | plane_cw;
 *
 * —— 同一个 plane_cw 造出两个值，基值不同（物理 PBA vs 逻辑 LBA）。 */
#define PLANE_CW_MASK GENMASK(PLANE_ADDR_WIDTH + CW_WIDTH - 1U, 0U)

/* plane 位必须紧邻 cw 位之上，中间不留空档 */
_Static_assert(PLANE_CW_MASK == NAND_FIELD_MASK(CW_WIDTH + PLANE_ADDR_WIDTH), "PLANE_CW_MASK 必须是连续的 [plane:1][cw:2]");

/* ── LBA → CW META ──
 *
 * META 存的是**本 CW 的扇区 LBA**：一个 page 有 4 CW，每个 CW 对应一个扇区 LBA。
 *   低 3 位 = [plane:1][cw:2]，高位保留 LBA 原有值。
 *
 * ⚠ 入参 lba 是**扇区** LBA（不是页 LBA）；plane 必须由调用者给
 *   —— 单靠 `lba & ~3` 会连 plane 位一起抹掉（plane0 CW1 与 plane1 CW0 会撞值）。
 * 与 PBA 的低 3 位同一套编码（PLANE_CW_MASK / PLANE_CW_SHIFT），
 * 故 desc->meta 与 desc->paa 可用同一个 plane_cw 造出。 */
static inline DWORD lba_to_meta(DWORD lba, DWORD plane, DWORD cw)
{
    /* meta 用的是 LBA/PBA 低 3 位坐标 [plane:1][cw:2]，不是 PAA 布局：
     * plane 必须在 PLANE_CW_SHIFT（bit 2），不能改用 PAA_PLANE_FIELD（bit 8）。 */
    const DWORD plane_bits = (DWORD)plane << PLANE_CW_SHIFT;
    const DWORD cw_bits    = cw & NAND_FIELD_MASK(CW_WIDTH);
    const DWORD plane_cw   = plane_bits | cw_bits;
    DWORD       meta       = (lba & ~PLANE_CW_MASK) | plane_cw;

    return meta;
}

/* ══════════════════════════════════════════════════════════════
 * 打包地址 → 展开地址 的转换器（PAA 侧）
 *
 * nand_addr_s（展开）  — 定义于文件开头；遍历路径用，字段直接访问不需要 shift
 * DWORD  (packed) — L2P 表存储接口用，32-bit 紧凑（**定义于 ftl/ftl_config.h**）
 *
 * 反向的 paa_from_addr() 定义在 PAA 段内；PBA 侧的构造/转换（pba_make / pba_pack /
 * pba_fields / pba_to_paa）落在 ftl/ftl_config.h §三。
 *
 * FTL 遍历路径直接用 pba_to_cmd（定义于 ftl_fc_interface.h）由 PBA 填入 FC 命令；
 * `addr_from_paa()` 保留为 NAND/FC 侧原语。
 * ══════════════════════════════════════════════════════════════ */

/* 从 PAA + CH/CE 构造 nand_addr_s（元数据固定位置 / Directory 查找结果用） */
static inline nand_addr_s addr_from_paa(BYTE ch, BYTE ce, DWORD paa)
{
    nand_addr_s addr;

    addr.ch    = ch;
    addr.ce    = ce;
    addr.lun   = paa_to_lun(paa);
    addr.block = paa_to_block(paa);
    addr.plane = paa_to_plane(paa);
    addr.page  = paa_to_page(paa);
    addr.cw    = paa_to_cw(paa);

    return addr;
}

/* ══════════════════════════════════════════════════════════════
 * 上电扫描结果（板级/物理事实）
 *
 * present      : 该 (ch,ce) target 是否有物理通路且 READ ID 匹配。
 * lun_count    : ONFI 参数页 logical_units（运行时实际值，不是宏）。
 * lun_present[]: 逐 LUN 用 READ STATUS ENHANCED (78h) 探测的结果；
 *                1 = 该 LUN 有响应。target 不存在时全 0。
 *
 * 紧凑 die 编号与 LUN→die 表在 FTL 层（ftl_config.h）。
 * ══════════════════════════════════════════════════════════════ */
typedef struct NAND_TARGET_INFORMATION_S
{
    BYTE present;
    BYTE lun_count;
    BYTE lun_present[LUN_NUM];
} nand_target_info_s;

extern nand_target_info_s g_nand_targets[CH_NUM][CE_NUM];

#endif /* NAND_CONFIG_H */
