#ifndef BIT_OPS_H
#define BIT_OPS_H

/*
 * bit_ops.h — 位 / 掩码 / 位计数 / 非对齐字节序（H15）
 *
 * 命名对齐 Linux 内核（include/linux/bits.h、bitfield.h、bitops.h、unaligned.h）：
 *   BIT(n) / BIT_ULL(n)              单 bit（32 / 64 位）
 *   目标 ABI：unsigned long = 32 位 ⇒ BIT / GENMASK 即 DWORD 宽度；64 位用 _ULL 版本。
 *   GENMASK(h, l) / GENMASK_ULL      连续掩码（h/l 为绝对位号）
 *   hweight32(v)                      位计数
 *   get_unaligned_le16/be16/le32/be32(p)
 *   put_unaligned_le32(v, p)
 *
 * 约束：
 *   · 宏只用于纯表达式；每个参数必须出现且仅出现一次，禁止带副作用的实参（H42）。
 *   · 移位量必须小于对应位宽（H23）；运行期移位量在入口校验。
 *   · 字段抽取/拼装用 Linux `FIELD_GET(mask, reg)` / `FIELD_PREP(mask, val)`：
 *     mask 必须是**已移位字段掩码**（`GENMASK(shift+width-1, shift)`），不是宽度掩码。
 */

#include "ssd_types.h"

/* ── 单 bit（32 位 / 64 位） ── */

#define BIT(n)     (1UL << (n))
#define BIT_ULL(n) (1ULL << (n))

/* ── 连续掩码 ── */

#define GENMASK(h, l)     (((~0UL) << (l)) & (~0UL >> (31U - (h))))
#define GENMASK_ULL(h, l) (((~0ULL) << (l)) & (~0ULL >> (63U - (h))))

/* ── 字段抽取 / 拼装（mask 为已移位字段掩码；mask=0 表示零宽字段） ── */

#define FIELD_SHIFT(mask)     (((mask) == 0U) ? 0U : (DWORD)__builtin_ctzll((unsigned long long)(mask)))
#define FIELD_GET(mask, reg)  (((reg) & (mask)) >> FIELD_SHIFT(mask))
#define FIELD_PREP(mask, val) ((((DWORD)(val)) << FIELD_SHIFT(mask)) & (mask))

/* ── 位计数 ── */

static inline DWORD hweight32(DWORD v)
{
    return (DWORD)__builtin_popcount((unsigned int)v);
}

/* ── 非对齐字节序读写（字节装配，避免对齐 / 别名 UB） ── */

static inline WORD get_unaligned_le16(const void *p)
{
    const BYTE *b = (const BYTE *)p;

    return (WORD)((WORD)b[0] | ((WORD)b[1] << 8));
}

static inline WORD get_unaligned_be16(const void *p)
{
    const BYTE *b = (const BYTE *)p;

    return (WORD)(((WORD)b[0] << 8) | (WORD)b[1]);
}

static inline DWORD get_unaligned_le32(const void *p)
{
    const BYTE *b = (const BYTE *)p;

    return (DWORD)b[0] | ((DWORD)b[1] << 8) | ((DWORD)b[2] << 16) | ((DWORD)b[3] << 24);
}

static inline DWORD get_unaligned_be32(const void *p)
{
    const BYTE *b = (const BYTE *)p;

    return ((DWORD)b[0] << 24) | ((DWORD)b[1] << 16) | ((DWORD)b[2] << 8) | (DWORD)b[3];
}

static inline void put_unaligned_le32(DWORD v, void *p)
{
    BYTE *b = (BYTE *)p;

    b[0] = (BYTE)v;
    b[1] = (BYTE)(v >> 8U);
    b[2] = (BYTE)(v >> 16U);
    b[3] = (BYTE)(v >> 24U);
}

#endif /* BIT_OPS_H */
