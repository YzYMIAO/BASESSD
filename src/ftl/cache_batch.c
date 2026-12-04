/*
 * cache_batch.c — FTL cache 流式序列（读 / 写，本仓自定）
 *
 * 职责：
 *   · cache read：连续 pair 页映射驻留且物理连续时，按窗口提交 START/SEQ/LAST；
 *   · cache program：首窗口 op49、中间 op44、断点末条 op48；窗口上限 4 pair 页；
 *   · 序列状态（ftl->dev->cache_stream.seq）跨窗口、跨 host 传输段保持；条件不满足一律
 *     回退普通读 / wbuf 写。
 *
 * 关键机制：
 *   · 是否进入序列由 cache_stream.read/write 顺序流检测器判定（连续 LBA 阈值），
 *     host 传输段边界不是断点；
 *   · 两个方向都按窗口标 FC chain，经 ftl_op_submit_batch 原子入队；
 *   · 读序列单段上限、写序列 Journal 顺序页配额 / 确认 FIFO / Open SB 余量共同
 *     决定窗口大小与断点；断点 = 物理/配额/命令尾，不是 block 边界。
 *
 * 与其他模块：
 *   · 上游：ftl_host_group_drain 调 read_try / write_try；
 *   · 下游：l2p_cache（驻留/预取）、journal（顺序页配额）、wbuf、allocator（页对/余量）、
 *     fc_interface（建链）、pending（子操作登记）、ftl_op（批量提交）。
 */

#include "cache_batch.h"

#include "assertion.h"
#include "dma.h" /* dma_mem_copy_2d_*：异步页拷贝流水 */
#include "fc_interface.h"
#include "field_mask.h"
#include "ftl.h"
#include "ftl_fc_interface.h"
#include "ftl_op.h"
#include "journal.h"
#include "l2p_cache.h"
#include "migrate.h"
#include "pending.h"
#include "ssd_compiler.h" /* SSD_CODE_FAST：拷贝流水放 Flash */
#include "ssd_types.h"
#include "timer.h" /* platform_now_ms（后台让行超时） */
#include "wbuf.h"

#include <string.h>

/* 文件级宏 / 类型 */
/* cache read 单条 run 的 pair 上限：**由 FC 资源决定，不是 FIFO 深度**。
 * 每 pair 占 FTL_LBA_PER_PAIR（8）个 desc / buffer，FC buffer 池 =
 * FC_BUFFER_POOL_DEPTH ⇒ pair 数 ≤ FC_BUFFER_POOL_DEPTH / FTL_LBA_PER_PAIR。
 * 实际批深再由 cache_batch_budget_is_sufficient() 逐级收缩（还要给后台留预留量）。 */
#define FTL_CACHE_READ_MAX_PAIRS (FC_BUFFER_POOL_DEPTH / FTL_LBA_PER_PAIR)

// 构建中的命令/pending 集合；只在 cache_read_submit 内使用。
typedef struct CACHE_READ_BUILD_S
{
    fc_cmd_s   *cmds[FTL_CACHE_READ_MAX_PAIRS];
    pend_req_s *pends[FTL_CACHE_READ_MAX_PAIRS];
    DWORD       n_pairs;
} cache_read_build_s;

/* cache program（流式写序列）
 *
 * 写序列的 START（49h FIRST）只在序列头，END（48h）只在断点；窗口之间全 44h。
 * 页的**最终结论滞后一页**：第 i 页由第 i+1 条命令的 FAIL_CACHE 确认，最后一页
 * 由 END 的 FAIL 确认（见 ftl_cache_write_member_finish）。
 */

// 一个写窗口的构建上下文；只在 ftl_cache_write_try 内使用。
typedef struct CACHE_WRITE_BUILD_S
{
    fc_cmd_s *cmds[FTL_CACHE_WRITE_MAX_PAGES];
    DWORD     pba[FTL_CACHE_WRITE_MAX_PAGES][PLANE_NUM];
    BYTE      pend_idx[FTL_CACHE_WRITE_MAX_PAGES];
    BYTE      n_cmd;
    BYTE      n_alloc;
    BYTE      n_pend;
    DWORD     copy_batch; /* 本窗口异步拷贝批次号（0 = 无） */
    DWORD     lba_step;   /* 同一 die 相邻页的 LBA 步长（单 die = FTL_LBA_PER_PAIR） */
} cache_write_build_s;

/* route 2：L2P 归属 = region owner；readiness / inflight / prefetch 都按 owner cache，
 * 不能拿 data die 的 cache（两者可以不同）。 */
static BOOL cache_l2p_resident(DWORD lba)
{
    l2p_cache_s *cache = l2p_cache_owner(lba);

    return (cache != NULL) && l2p_is_resident(cache, lba);
}

static BOOL cache_any_inflight(DWORD lba)
{
    l2p_cache_s *cache = l2p_cache_owner(lba);

    return (cache != NULL) && l2p_cache_any_inflight(cache);
}

static void cache_prefetch_region(DWORD global_region)
{
    l2p_cache_s *cache = l2p_cache_workspace_get(l2p_region_owner_die(global_region));

    if (cache != NULL)
    {
        SSD_DISCARD(l2p_region_prefetch(cache, global_region));
    }
}

/* ── batch ── */

/**
 * @brief host cache batch（读/写）共享的资源判据。
 *
 * = FC 命令 / desc / buffer / SQ 余量（ftl_fc_host_budget_ok_n）+
 *   pending 表余量。读 / 写 batch 都走这一个入口，避免两份逐字重复的资源检查。
 *
 * @param ftl 实例（提供 pending 表；非 NULL）。
 * @param n   本次 batch 计划提交的子操作数。
 *
 * @return true = 两类资源都够；false = 至少一类不足（调用者应拒绝或降级）。
 */
static BOOL cache_batch_budget_is_sufficient(const ftl_ctx_s *ftl, DWORD n)
{
    ASSERT(ftl != NULL);

    if (ftl_fc_host_budget_ok_n(n) == false)
    {
        return false;
    }

    const DWORD pend = pend_slot_count(ftl->dev->pending);

    if (pend > FTL_PENDING_MAX)
    {
        return false;
    }

    const DWORD room    = FTL_PENDING_MAX - pend;
    const BOOL  pend_ok = (n <= room);

    return pend_ok;
}

/**
 * @brief 本请求所属 host 命令的结束 LBA（exclusive）。
 *
 * = 本请求剩余 + 同一命令在本请求之后还剩的 LBA（`cmd_remaining`，来自控制器）。
 * 只用于 cache 序列 END/LAST 的落点判定：器件要求收尾命令落在最后一个数据页/读命令上。
 *
 * @param g      当前完成组（提供 cmd_remaining）
 * @param lba    本请求内的当前位置
 * @param remain 本组剩余 LBA 数（走到这里时 = 请求结束 - lba）
 * @return 命令结束 LBA（exclusive）
 */
static DWORD cache_batch_cmd_end(const pend_group_s *g, DWORD lba, DWORD remain)
{
    const DWORD end = lba + remain + g->cmd_remaining;

    return end;
}

/* ── seq ── */

/**
 * @brief 后台让行：host 此刻是否必须暂缓开新序列
 *
 * 后台（L2P 加载等）被门控拒绝时置 `yield_pending`，host 连续流不能立刻开新窗口
 * 把门控重新占住，否则后台会一直被拒到调用者超时。超时（后台自身提交不出去）
 * 则忽略让行，避免后台故障饿死 host。
 *
 * @param seq cache 序列状态
 * @return true = 本轮不要开新序列
 */
static BOOL cache_seq_yield_check(ftl_cache_seq_s *seq)
{
    if (seq->yield_pending == false)
    {
        return false;
    }

    const DWORD now_ms = platform_now_ms();

    if ((now_ms != 0U) && (seq->yield_ms != 0U) && ((now_ms - seq->yield_ms) > FTL_CACHE_SEQ_YIELD_MAX_MS))
    {
        seq->yield_pending = false;
        seq->yield_ms      = 0U;
        return false;
    }

    return true;
}

// 纯谓词已内联到 ftl_cache.h（收 ftl_cache_stream_s *）；本文件只留改状态的入口。

/**
 * @brief 请求下一窗口有序收尾
 *
 * @param ftl 实例
 */
void ftl_cache_seq_request_break(ftl_ctx_s *ftl)
{
    ftl->dev->cache_stream.seq.break_requested = true;
}

/**
 * @brief 请求 host 暂不开新序列，给后台一次提交机会
 *
 * @param ftl    实例
 * @param now_ms 当前毫秒时基（0 = 时钟缺失，不置位）
 */
void ftl_cache_seq_request_yield(ftl_ctx_s *ftl, DWORD now_ms)
{
    if ((now_ms != 0U) && (ftl->dev->cache_stream.seq.yield_pending == false))
    {
        ftl->dev->cache_stream.seq.yield_pending = true;
        ftl->dev->cache_stream.seq.yield_ms      = now_ms;
    }
}

/**
 * @brief 兑现后台让行（清 yield_pending / yield_ms）
 *
 * @param ftl 实例
 */
void ftl_cache_seq_yield_clear(ftl_ctx_s *ftl)
{
    ftl->dev->cache_stream.seq.yield_pending = false;
    ftl->dev->cache_stream.seq.yield_ms      = 0U;
}

/* ── read ── */

/**
 * @brief 纯探针：一个 pair 的 8 条 L2P 是否全部驻留（**不触发加载**）。
 *
 * @param ftl  实例（只读）。
 * @param base pair 起始 LBA。
 *
 * @return true = 8 条全部驻留；false = 至少一条缺失/正在加载。
 *
 * @note 序列打开时不能调 `l2p_read`：它起的加载读会被 FTL 门控挡住（同通道门控），
 *       本函数因此只查驻留状态。驻留 = CLEAN/DIRTY/FLUSHING，`l2p_read` 不会再起加载。
 */
static BOOL cache_read_pair_is_resident(DWORD base)
{
    for (BYTE k = 0U; k < FTL_LBA_PER_PAIR; k++)
    {
        if (cache_l2p_resident(base + k) == false)
        {
            return false;
        }
    }

    return true;
}

/**
 * @brief 校验一个 pair 的 L2P 映射、plane/拓扑与页内一致性。
 *
 * @param ftl      实例（只读）。
 * @param base     本 pair 的起始 LBA（对齐到 FTL_LBA_PER_PAIR）。
 * @param pair_pba 出参：每 plane 的 PBA；未映射的 plane 填 NAND_PBA_INVALID。
 * @param defer    出参：置 true 表示某次 l2p_read 遇 LOADING（已起加载），调用者可下轮重试。
 *
 * @return true = 该 pair 可整对 cache 读；false = 不可（wbuf 未落盘 / 未映射 /
 *         拓扑不符 / 非同一页）。
 */
static BOOL cache_read_probe_pair(const ftl_ctx_s *ftl, DWORD base, DWORD pair_pba[PLANE_NUM], BOOL *defer)
{
    for (BYTE p = 0U; p < PLANE_NUM; p++)
    {
        pair_pba[p] = NAND_PBA_INVALID;
    }

    for (BYTE k = 0U; k < FTL_LBA_PER_PAIR; k++)
    {
        const DWORD l      = base + k;
        DWORD       wr_pba = NAND_PBA_INVALID;

        if (wb_has_lba_any(l))
        {
            return false; /* 写缓冲未落盘：走普通读的 wbuf 快路径 */
        }
        if (ftl_cache_write_lookup(ftl, l, &wr_pba) == true)
        {
            return false; /* 已编程未确认：真值不在 L2P，走普通读 */
        }
        if (ftl_cache_write_lba_is_failed(ftl, l) == true)
        {
            return false; /* 已判失败未撤销：交给普通读报 IO_ERROR */
        }

        DWORD              p  = NAND_PBA_INVALID;
        const ftl_status_e st = l2p_read_owner(l, &p);

        if (st == FTL_AGAIN)
        {
            *defer = true;
            return false;
        }

        const BOOL pba_ok = (st == FTL_OK) && (p != NAND_PBA_INVALID) && pba_is_valid(p);
        if (pba_ok == false)
        {
            return false;
        }

        const BYTE pl         = pba_to_plane(p);
        const BOOL same_plane = (pl < PLANE_NUM) && (pl == ftl_lba_plane(l));
        const BOOL same_topo  = (pba_to_die(p) == ftl->die);

        if ((same_plane == false) || (same_topo == false))
        {
            return false; /* 映射表损坏/跨实例：交给普通读路径报错 */
        }

        if (pair_pba[pl] != NAND_PBA_INVALID)
        {
            const BOOL same_page  = pba_same_page(pair_pba[pl], p);
            const BOOL same_block = (pba_to_block(pair_pba[pl]) == pba_to_block(p));

            if ((same_page == false) || (same_block == false))
            {
                return false;
            }
        }
        pair_pba[pl] = p;
    }

    return true;
}

/**
 * @brief `next` 这一 pair 是否是 `prev` 在器件语义下的物理下一对。
 *
 * 两种合法形态（READ PAGE CACHE SEQUENTIAL 31h **不带地址**，由器件内部自增取下一页）：
 *   · 同 block 且 page + 1；
 *   · 每个 plane 都到 block + 1 且 page == 0——31h 在 block 末页之后进入下一个
 *     logical block（MT29F4G08 datasheet「Read Cache Operations」节（链接见 `docs/reference/README.md`））。
 * two-plane 的 31h 让「每个已寻址 plane」各前进一页 ⇒ 两 plane 必须**同时**成立。
 * 跨 die/LUN 由 probe 的同拓扑检查挡住（31h 禁止跨 die）。
 *
 * @param prev 上一对 PBA（每 plane 一个，已通过 probe）
 * @param next 待判的一对 PBA（每 plane 一个，已通过 probe）
 *
 * @return true = 可以用 SEQ(46h) 继续；false = 必须在上一对用 LAST(47h) 收尾。
 */
static BOOL cache_read_pair_is_contiguous(const DWORD prev[PLANE_NUM], const DWORD next[PLANE_NUM])
{
    for (BYTE p = 0U; p < PLANE_NUM; p++)
    {
        const WORD prev_block = pba_to_block(prev[p]);
        const BYTE prev_page  = pba_to_page(prev[p]);
        const WORD next_block = pba_to_block(next[p]);
        const BYTE next_page  = pba_to_page(next[p]);

        if ((next_block == prev_block) && (next_page == (BYTE)(prev_page + 1U)))
        {
            continue;
        }

        if ((next_page == 0U) && (next_block == (WORD)(prev_block + 1U)))
        {
            continue;
        }

        return false;
    }

    return true;
}

/**
 * @brief 收集可连续 cache 读的 pair，并在窗口末尾做一对 lookahead。
 *
 * @param req       本次 cache read 的公共参数（max_pairs 由调用者按资源/run 上限收紧）。
 * @param pba       出参：已收集的 pair 物理地址（每 pair 每 plane）。
 * @param defer     出参：收集过程中遇到 L2P 加载（已起加载），调用者应下轮重试。
 * @param run_ended 出参：true = 下一页是物理/L2P/块/total 边界（本窗口末条应 LAST）；
 *                  false = 收集到窗口上限且下一页可续（末条 MORE）。
 *
 * @return 收集到的完整且连续 pair 数（0..max_pairs）。
 *
 * @note lookahead 只用纯驻留探针 `l2p_is_resident()`；**不能** `l2p_read`——
 * 序列打开时它起的加载读会被 FTL 门控挡住，造成死锁。
 */
static DWORD cache_read_collect(const ftl_cache_io_req_s *req, DWORD max_pairs, DWORD pba[FTL_CACHE_READ_MAX_PAIRS][PLANE_NUM], BOOL *defer, BOOL *run_ended)
{
    DWORD n_pairs = 0U;

    *run_ended = false;

    for (DWORD j = 0U; j < max_pairs; j++)
    {
        const DWORD base = req->lba + (j * req->lba_step);
        DWORD       pair_pba[PLANE_NUM];

        if (cache_read_probe_pair(req->ftl, base, pair_pba, defer) == false)
        {
            *run_ended = true;
            break;
        }

        // 两 plane 必须都有效且页号相同：这是 multi-plane 命令的器件约束
        // （ONFI 3.2 / Micron datasheet 要求同一页地址），不是本仓的特化。
        BOOL complete = true;
        for (BYTE p = 0U; p < PLANE_NUM; p++)
        {
            if (pair_pba[p] == NAND_PBA_INVALID)
            {
                complete = false;
                break;
            }
        }
        // 跨 plane 必须比**页号字段**：`pba_page()` 保留 plane/block 位，两 plane
        // 的同一页号取出来必然不等（Policy B 下两 plane 块号也可能不同）。
        for (BYTE p = 1U; complete && (p < PLANE_NUM); p++)
        {
            complete = (pba_to_page(pair_pba[p]) == pba_to_page(pair_pba[0]));
        }
        if (complete == false)
        {
            *run_ended = true;
            break;
        }

        // 当前 pair 必须紧接上一 pair 的物理页（同 block 的 page+1，或跨到 block+1 的
        // page 0）；否则只提交已收集的前缀。见 cache_read_pair_is_contiguous。
        if ((j > 0U) && (cache_read_pair_is_contiguous(pba[j - 1U], pair_pba) == false))
        {
            *run_ended = true;
            break;
        }

        for (BYTE p = 0U; p < PLANE_NUM; p++)
        {
            pba[j][p] = pair_pba[p];
        }
        n_pairs++;
    }

    // 断点 lookahead：窗口收满后探一对（不提交），决定本窗口末条 LAST 还是 MORE。
    if ((n_pairs == max_pairs) && (n_pairs > 0U))
    {
        const DWORD next_base = req->lba + (n_pairs * req->lba_step);

        if ((next_base > L2P_GLOBAL_LBA_MAX) || (FTL_LBA_PER_PAIR > (L2P_GLOBAL_LBA_MAX - next_base)))
        {
            *run_ended = true; /* 键空间到头：本实例不会再有后续数据 */
        }
        else if (cache_read_pair_is_resident(next_base) == false)
        {
            *run_ended = true; /* 8 条 L2P 未全驻留：下一个序列预加载后再来 */
        }
        else
        {
            DWORD look_pba[PLANE_NUM];
            BOOL  look_defer = false;

            if (cache_read_probe_pair(req->ftl, next_base, look_pba, &look_defer) == false)
            {
                *run_ended = true; /* 下一页不可 cache 读（未映射/物理/拓扑/wbuf） */
            }
            else
            {
                // probe 已保证两 plane 有效、同页；这里只判物理连续性
                // （同 block 的 page+1，或跨到 block+1 的 page 0）。
                *run_ended = (cache_read_pair_is_contiguous(pba[n_pairs - 1U], look_pba) == false);
            }
        }
    }

    return n_pairs;
}

/**
 * @brief 构建命令与 pending；失败时在 build_fail 统一回收。
 *
 * @param b   构建上下文：n_pairs 为入参，cmds / pends 为出参。
 * @param req 本次 cache read 的公共参数。
 * @param pba 每个 pair 每 plane 的物理地址。
 *
 * @return true = 全部命令与 pending 建好；false = 建链或 pending 不足，已回滚。
 */
static BOOL cache_read_build(cache_read_build_s *b, const ftl_cache_io_req_s *req, DWORD pba[FTL_CACHE_READ_MAX_PAIRS][PLANE_NUM], BOOL start_seq, BOOL end_seq)
{
    // host cache 读也走同一预算：否则 NTFS 元数据读会吃掉给后台留的命令/buffer，
    // 与写路径一样把池打成 cmd=0/buf=0。false ⇒ 调用者按 AGAIN 重试。
    if (ftl_fc_host_budget_ok_n(b->n_pairs) == false)
    {
        return false;
    }

    fc_cmd_id_t cmd_ids[FTL_CACHE_READ_MAX_PAIRS];

    for (DWORD i = 0U; i < b->n_pairs; i++)
    {
        // host 读命令走后台额度：不得吃掉 L2P demand load 的 CRIT 预留槽。
        b->cmds[i] = ftl_cmd_alloc_class(FC_CMD_CLASS_BG);

        if (b->cmds[i] == NULL)
        {
            goto build_fail;
        }
        cmd_ids[i] = b->cmds[i]->cmd_id;

        fc_cmd_s *cmd = b->cmds[i];

        // 单页尾（续序列的最后一个 pair）也走 LAST；新序列不允许单页（调用者保证 ≥2）。
        if ((i == (b->n_pairs - 1U)) && (end_seq == true))
        {
            cmd->config.operation = OP_READ_PAGE_CACHE_LAST_MP;
        }
        else if (i == 0U)
        {
            cmd->config.operation = (start_seq == true) ? OP_READ_PAGE_CACHE_START_SEQ_MP : OP_READ_PAGE_CACHE_SEQ_MP;
        }
        else
        {
            cmd->config.operation = OP_READ_PAGE_CACHE_SEQ_MP;
        }

        cmd->config.multi_plane = PLANE_NUM;
        cmd->config.cw_count    = CW_NUM - 1U;
        cmd->config.crc         = FC_CRC_ENABLE;
        cmd->config.random      = FC_RANDOM_ENABLE;
        cmd->config.ldpc        = FC_ECC_MODE_NORMAL;
        // 整条 run 是一条 FC chain：只有末条 END。FC 据此在跨填充轮次续批时
        // 锁住该 LUN，另一队列（HSQ/SQ）的命令回推，序列不会被劈开。
        cmd->config.chain       = (i + 1U < b->n_pairs) ? FC_CHAIN_MORE : ((end_seq == true) ? FC_CHAIN_END : FC_CHAIN_MORE);
        cmd->config.page_type   = FC_PAGE_TYPE_LP;
        cmd->meta               = ftl_lba_pair_base(req->lba + (i * req->lba_step));

        if (ftl_cmd_build_ppa_pair_cw(cmd, pba[i], FTL_CACHE_FULL_CW) != FTL_OK)
        {
            goto build_fail;
        }
    }

    for (DWORD i = 0U; i < b->n_pairs; i++)
    {
        b->pends[i] = pend_alloc(req->ftl->dev->pending, cmd_ids[i]);

        if (b->pends[i] == NULL)
        {
            goto build_fail;
        }

        pend_req_s *pending = b->pends[i];

        pending->owners     = ftl_group_bit(req->gi);
        pending->op         = PENDING_OP_READ_CACHE;
        pending->n_cw       = FTL_LBA_PER_PAIR;
        pending->cw_bitmap  = 0U;
        pending->lba        = ftl_lba_pair_base(req->lba + (i * req->lba_step));
        pending->buffer     = (BYTE *)req->buffer + (i * req->lba_step * FTL_IU_BYTES);
        pending->cache_role = PEND_CACHE_ROLE_NONE;

        ftl_pba_plane_invalidate(pending->new_pba);

        pend_validate(pending);
    }

    return true;

build_fail:
    for (DWORD i = 0U; i < b->n_pairs; i++)
    {
        if (b->pends[i] != NULL)
        {
            pend_remove(req->ftl->dev->pending, b->pends[i]->cmd_id);
        }
        if (b->cmds[i] != NULL)
        {
            fc_command_release(b->cmds[i]->cmd_id);
        }
    }
    return false;
}

/**
 * @brief 建命令与 pending 并提交 N 个 cache 读 pair。
 *
 * @param req     本次 cache read 的公共参数。
 * @param n_pairs 已收集的 pair 数（新序列 ≥ FTL_CACHE_READ_MIN_PAIRS；续序列尾可为 1）。
 * @param pba     每个 pair 每 plane 的物理地址。
 *
 * @return FTL_CACHE_READ_OK 整批已提交；FTL_CACHE_READ_AGAIN 建链失败或整批入队遇
 *         瞬态背压（全批回滚，可下轮重试）；FTL_CACHE_READ_ERROR 永久提交失败。
 */
static ftl_cache_read_result_e cache_read_submit(const ftl_cache_io_req_s *req, DWORD n_pairs, DWORD pba[FTL_CACHE_READ_MAX_PAIRS][PLANE_NUM], BOOL start_seq, BOOL end_seq)
{
    cache_read_build_s b;

    memset(&b, 0, sizeof(b));
    b.n_pairs = n_pairs;

    if (cache_read_build(&b, req, pba, start_seq, end_seq) == false)
    {
        req->ftl->dev->cache_stream.read_fallbacks++;
        return FTL_CACHE_READ_AGAIN;
    }

    // 记账必须早于 submit：完成可能在本轮 drain 之后立刻被泵处理。
    for (DWORD i = 0U; i < b.n_pairs; i++)
    {
        pend_group_add_subop(req->ftl->dev->pending, req->gi);
    }

    // 整条 run 原子入队：FC 的 chain 机制要求链成员在同一队列**连续**入队；
    // 逐条提交在资源不足时会留下半条链（前半已入队、后半没进），链语义被破坏。
    // 序列所有者通道：门控对本批旁路（其他提交会被延迟并置 break_requested）。
    const BOOL owner_prev = req->ftl->dev->cache_stream.seq.owner_submit;

    req->ftl->dev->cache_stream.seq.owner_submit = true;
    const ftl_status_e submit_status             = ftl_op_submit_batch(b.cmds, b.n_pairs, FTL_OP_HOST_IO, NULL);
    req->ftl->dev->cache_stream.seq.owner_submit = owner_prev;

    if (submit_status != FTL_OK)
    {
        // 整批未入队：命令、pending、组子操作计数全部回滚。
        for (DWORD i = 0U; i < b.n_pairs; i++)
        {
            pend_remove(req->ftl->dev->pending, ftl_cmd_id(b.cmds[i]));
            fc_command_release(b.cmds[i]->cmd_id);
            pend_group_drop_subop(req->ftl->dev->pending, req->gi);
        }

        req->ftl->dev->cache_stream.read_fallbacks++;

        // 瞬态背压可重试；链契约违反等编程错误是永久失败（H38）。
        const ftl_cache_read_result_e result = (submit_status == FTL_AGAIN) ? FTL_CACHE_READ_AGAIN : FTL_CACHE_READ_ERROR;

        return result;
    }

    req->ftl->dev->cache_stream.read_batches++;
    req->ftl->dev->cache_stream.read_pairs += b.n_pairs;
    return FTL_CACHE_READ_OK;
}

/**
 * @brief host 读的 cache 命中尝试
 *
 * pair 对齐 / 组有效 / 序列方向与接续点任一不满足即 DECLINED，交调用者回退
 * 普通读。
 *
 * @param req  读写尝试请求（ftl / gi / lba / buffer / remain / lba_step）
 * @param used 输出：消费的 LBA 数
 * @return OK / DECLINED / AGAIN / ERROR
 */
ftl_cache_read_result_e ftl_cache_read_try(const ftl_cache_io_req_s *io_req, DWORD *used)
{
    ASSERT(io_req != NULL);
    ASSERT(io_req->ftl != NULL);
    ASSERT(used != NULL);

    ftl_ctx_s *const ftl      = io_req->ftl;
    const WORD       gi       = io_req->gi;
    const DWORD      lba      = io_req->lba;
    const DWORD      remain   = io_req->remain;
    const DWORD      lba_step = io_req->lba_step;

    if (ftl_lba_is_pair_aligned(lba) == false)
    {
        return FTL_CACHE_READ_DECLINED;
    }

    if ((gi >= FTL_GROUP_MAX) || (ftl->dev->pending->groups[gi].used == false))
    {
        return FTL_CACHE_READ_DECLINED;
    }

    const pend_group_s *g   = &ftl->dev->pending->groups[gi];
    ftl_cache_seq_s    *seq = &ftl->dev->cache_stream.seq;

    // 续序列：方向与接续点必须一致（host 传输段边界不是断点）。
    // 上下文不同 / 续接点不一致（乱序、空洞）⇒ 这条序列已不可能由本组续；若仍
    // active 必须先释放状态，否则普通读回退会被门控永久挡回（owner 槽位可能已被
    // 复用，idle 守卫也等不到）。
    if (seq->active == true)
    {
        if (seq->kind != FTL_CACHE_SEQ_READ)
        {
            return FTL_CACHE_READ_DECLINED; /* 写序列由写路径收尾 */
        }
        if (seq->next_lba != lba)
        {
            ftl_cache_seq_release(ftl);
            return FTL_CACHE_READ_DECLINED;
        }
    }
    else if (ftl->dev->cache_stream.read.active == false)
    {
        return FTL_CACHE_READ_DECLINED; /* FTL 顺序流检测器未判为顺序读 */
    }

    // 本 host 命令的结束（= 本请求之后仍属于同一命令的 LBA 也在内）：只用于 END 落点。
    const DWORD cmd_end = cache_batch_cmd_end(g, lba, remain);

    // 新序列至少 2 个 pair；**续序列允许 1 个 pair 的尾巴**（单条 LAST 收尾）。
    const BOOL starting = (seq->active == false);

    if ((starting == true) && (cache_seq_yield_check(seq) == true))
    {
        return FTL_CACHE_READ_AGAIN; /* 后台让行：本轮不开新序列，也不退回普通读抢门控 */
    }

    // 同写路径：起点未 pair 对齐的 host 段不开序列（跨段续接点必然对不上）。
    if ((starting == true) && (ftl_lba_is_pair_aligned((DWORD)g->lba) == false))
    {
        return FTL_CACHE_READ_DECLINED;
    }

    const DWORD min_pairs    = (starting == true) ? FTL_CACHE_READ_MIN_PAIRS : 1U;
    const DWORD remain_pages = remain / FTL_LBA_PER_PAIR;

    if (remain_pages < min_pairs)
    {
        if (seq->active == true)
        {
            ftl_cache_seq_release(ftl); /* 本组没有可续的完整 pair：不能留着序列挡门控 */
        }
        return FTL_CACHE_READ_DECLINED;
    }

    // 新序列：预加载 L2P region（一个 region = L2P_ENTRIES_PER_REGION 条 entry）。
    if (starting == true)
    {
        // START 的探测范围只看当前一个 region 的跨度（起点不对齐时最多跨 2 个
        // L2P region）；序列单段上限 128 pair = 2 个 region，预取只覆盖下一个
        // region，再下一个靠 lookahead 驻留检查安全降级。cache 行整 region 一条，
        // 两行不会互相驱逐。
        DWORD probe_end = lba + L2P_ENTRIES_PER_REGION;

        if (probe_end > cmd_end)
        {
            probe_end = cmd_end;
        }

        if ((probe_end - lba) >= (FTL_CACHE_READ_MIN_PAIRS * FTL_LBA_PER_PAIR))
        {
            const DWORD last_base = ftl_lba_pair_base(probe_end - 1U);
            DWORD       p0        = NAND_PBA_INVALID;
            DWORD       p1        = NAND_PBA_INVALID;

            const ftl_status_e s0 = l2p_read_owner(lba, &p0);
            const ftl_status_e s1 = l2p_read_owner(last_base, &p1);

            // 与写路径同口径：预加载下一个全局 region，让序列能跨 region 边界。
            const DWORD next_region = lba_next_region_base(lba);

            if ((next_region != FTL_LBA_INVALID) && (next_region < FTL_LBA_MAX))
            {
                // L2P region 是所有 data die 共享的键空间；不按当前 data die 过滤。
                cache_prefetch_region(lba_to_global_region(next_region));
            }

            if ((s0 == FTL_AGAIN) || (s1 == FTL_AGAIN))
            {
                // 只认**在飞命令**（启动失败 ≠ 有进展）
                ftl->dev->flags.l2p_defer = cache_any_inflight(lba);
                ftl->dev->cache_stream.read_declines++;
                return FTL_CACHE_READ_AGAIN;
            }
        }
    }

    DWORD max_pairs = remain_pages;

    if (max_pairs > FTL_CACHE_READ_MAX_PAIRS)
    {
        max_pairs = FTL_CACHE_READ_MAX_PAIRS;
    }

    // 单段上限：跨 block 续接后序列仍需要一个与器件无关的收尾点——读序列期间该 die
    // 的 cache 寄存器被占用（ARDY = 0），程序命令发不进去，断点就是后台元数据在本实例
    // 上的让步点（见 cache_batch.h 的 FTL_CACHE_READ_MAX_RUN_PAIRS）。
    const DWORD run_used = (starting == true) ? 0U : seq->run_pairs;

    if (run_used >= FTL_CACHE_READ_MAX_RUN_PAIRS)
    {
        // 不变量：吃到上限的那一窗口必须已带 LAST 收尾 ⇒ 这里不应再看到 active。
        ASSERT_MSG(run_used < FTL_CACHE_READ_MAX_RUN_PAIRS, "cache read run over max: run=%lu", run_used);
        ftl_cache_seq_release(ftl);
        return FTL_CACHE_READ_DECLINED;
    }

    const DWORD run_left = FTL_CACHE_READ_MAX_RUN_PAIRS - run_used;

    if (max_pairs > run_left)
    {
        max_pairs = run_left;
    }

    if (max_pairs < min_pairs)
    {
        return FTL_CACHE_READ_DECLINED;
    }

    DWORD pba[FTL_CACHE_READ_MAX_PAIRS][PLANE_NUM];
    BOOL  defer     = false;
    BOOL  run_ended = false;
    DWORD collected = cache_read_collect(io_req, max_pairs, pba, &defer, &run_ended);

    if (collected < min_pairs)
    {
        ftl->dev->cache_stream.read_declines++;
        if (defer == true)
        {
            ftl->dev->flags.l2p_defer = cache_any_inflight(lba);
        }
        if (seq->active == true)
        {
            // 续窗口连第一个 pair 都收不到：无法给已打开的序列发 LAST。
            // 放弃序列状态，下轮以新 START 重来（设备侧未收尾的序列由 START 重置，
            // ）。不放弃的话普通读会被门控永久挡回。
            ftl_cache_seq_release(ftl);
        }
        const ftl_cache_read_result_e result = (defer != false) ? FTL_CACHE_READ_AGAIN : FTL_CACHE_READ_DECLINED;

        return result;
    }

    const DWORD after        = lba + (collected * lba_step);
    // 本组剩余不足一个 pair（命令尾 1..7 LBA）：其余 LBA 只能走普通读，
    // 必须在这里 LAST 收尾，否则普通读会被序列门控永久挡回。
    const DWORD remain_after = remain - (collected * FTL_LBA_PER_PAIR);
    const DWORD tail_lbas    = (after < cmd_end) ? (cmd_end - after) : 0U;
    // 命令边界**不是**断点：序列跨 host 命令保持打开（START 只在 LBA 流头）。
    // 断点 = 物理/region 不连续 / D4 / 命令尾不足一对。
    BOOL end_seq             = ((run_ended == true) || (seq->break_requested == true) ||
                    ((remain_after > 0U) && (remain_after < FTL_LBA_PER_PAIR)) ||
                    ((tail_lbas > 0U) && (tail_lbas < FTL_LBA_PER_PAIR)));

    DWORD n = collected;

    while ((n > min_pairs) && (cache_batch_budget_is_sufficient(ftl, n) == false))
    {
        n--;
    }

    if (cache_batch_budget_is_sufficient(ftl, n) == false)
    {
        ftl->dev->cache_stream.read_fallbacks++;
        // 序列打开时不能回退普通读（会劈开设备序列）⇒ 重试等资源。
        const ftl_cache_read_result_e result = (seq->active != false) ? FTL_CACHE_READ_AGAIN : FTL_CACHE_READ_DECLINED;

        return result;
    }

    if (n < collected)
    {
        end_seq = false; // 只提交前缀：run 未到终点
    }

    // 本窗口吃到单段上限 ⇒ 必须在本窗口最后一对发 LAST（下一段重新 START）。
    if ((run_used + n) >= FTL_CACHE_READ_MAX_RUN_PAIRS)
    {
        end_seq = true;
    }

    const BOOL                    start_seq = (starting == true);
    const ftl_cache_read_result_e r         = cache_read_submit(io_req, n, pba, start_seq, end_seq);

    if (r == FTL_CACHE_READ_OK)
    {
        *used = n * FTL_LBA_PER_PAIR;

        if ((end_seq == true) && (seq->break_requested == true))
        {
            ftl->dev->cache_stream.seq_breaks++; /* D4：后台/其他提交触发的断点 */
        }

        seq->kind      = FTL_CACHE_SEQ_READ;
        seq->die       = ftl->die;
        seq->owner_gi  = gi;
        seq->next_lba  = lba + (n * lba_step);
        seq->lba_step  = lba_step;
        seq->idle_ms   = 0U;
        seq->run_pairs = (starting == true) ? n : (seq->run_pairs + n);

        if (starting == true)
        {
            seq->draining = false;                /* 新序列接管门控：旧读序列的排空标记作废 */
            ftl->dev->cache_stream.read_starts++; /* 观测：batches / starts = 平均段长 */
        }

        if (end_seq == true)
        {
            seq->active          = false;
            seq->draining        = true; /* 命令还在飞：门控保持关闭直到排空 */
            seq->idle_ms         = 0U;
            seq->run_pairs       = 0U;
            seq->break_requested = false;
        }
        else
        {
            seq->active   = true;
            seq->draining = false;
        }
    }

    return r;
}

/* ── demand_window ── */

/**
 * @brief 开 demand L2P 独立提交窗口
 *
 * confirm 依赖的 region 未驻留、且没有在飞 load 时调用。窗口只挡**新** cache
 * 序列，不打断已有序列。
 *
 * @param ftl    实例
 * @param now_ms 当前毫秒时基（0 = 时钟缺失）
 * @return true = 窗口有效（本次或此前已开）；false = 时钟缺失 / 本轮已超时
 */
BOOL ftl_cache_demand_window_open(ftl_ctx_s *ftl, DWORD now_ms)
{
    ASSERT(ftl != NULL);

    ftl_l2p_demand_window_s *w = &ftl->dev->cache_stream.l2p_demand;

    if (now_ms == 0U)
    {
        return false; /* 时钟缺失：保持原有 100 ms bounded failure */
    }
    if (w->state == FTL_L2P_DEMAND_WINDOW_OPEN)
    {
        return true;
    }
    if (w->state == FTL_L2P_DEMAND_WINDOW_EXPIRED)
    {
        return false; /* 本轮已超时，等 parked 清空后再重置 */
    }

    w->state = FTL_L2P_DEMAND_WINDOW_OPEN;
    timer_deadline_arm(&w->deadline, now_ms, FTL_L2P_DEMAND_WINDOW_MS);
    ftl->dev->cache_stream.demand_window_open++;
    return true;
}

/**
 * @brief 清 demand L2P 独立提交窗口
 *
 * @param ftl 实例
 */
void ftl_cache_demand_window_clear(ftl_ctx_s *ftl)
{
    ASSERT(ftl != NULL);

    ftl_l2p_demand_window_s *w = &ftl->dev->cache_stream.l2p_demand;

    w->state = FTL_L2P_DEMAND_WINDOW_IDLE;
    timer_deadline_clear(&w->deadline);
}

/**
 * @brief 当前 demand L2P 窗口是否仍在阻止开新 cache 序列（超时转 EXPIRED）
 *
 * @param ftl 实例
 * @return true = 暂不要开新序列；false = 无窗口 / 已超时
 */
BOOL ftl_cache_demand_window_check(ftl_ctx_s *ftl)
{
    ASSERT(ftl != NULL);

    ftl_l2p_demand_window_s *w = &ftl->dev->cache_stream.l2p_demand;

    if (w->state != FTL_L2P_DEMAND_WINDOW_OPEN)
    {
        return false;
    }

    const DWORD now_ms = platform_now_ms();

    if ((now_ms != 0U) && timer_deadline_expired(&w->deadline, now_ms))
    {
        w->state = FTL_L2P_DEMAND_WINDOW_EXPIRED;
        timer_deadline_clear(&w->deadline);
        ftl->dev->cache_stream.demand_window_expired++;
        return false;
    }

    ftl->dev->cache_stream.demand_window_blocked++;
    return true;
}

/* ── write ── */

/* ── 异步页拷贝流水 ── */

/**
 * @brief 开一个新的拷贝批次（设备级流水）
 *
 * @return 批次号（非 0；用于整窗失败取消）
 */
SSD_CODE_FAST DWORD cache_batch_copy_begin(void)
{
    ftl_cache_stream_s *stream = &g_ftl_dev.cache_stream;

    stream->copy_batch_next++;
    if (stream->copy_batch_next == 0U)
    {
        stream->copy_batch_next = 1U; /* 0 = 无批次 */
    }
    return stream->copy_batch_next;
}

/**
 * @brief 把一页的拷贝排入异步流水
 *
 * @param owner  构建窗口的 die 后端（DMA 完成 cookie）
 * @param batch  批次号
 * @param cmd_id 该页命令
 * @param ids    连续 FC buffer run
 * @param src    host 页源
 * @return true 已入队；false 队列满
 */
SSD_CODE_FAST BOOL cache_batch_copy_enqueue(ftl_ctx_s *owner, DWORD batch, fc_cmd_id_t cmd_id, const fc_buf_id_t ids[], const void *src)
{
    ASSERT(owner != NULL);
    ASSERT(ids != NULL);
    ASSERT(src != NULL);
    ASSERT(batch != 0U);

    ftl_cache_stream_s *stream = &g_ftl_dev.cache_stream;

    if (stream->copy_count >= FTL_CACHE_COPY_DEPTH)
    {
        return false;
    }

    const BYTE            idx = ((stream->copy_head + stream->copy_count) % FTL_CACHE_COPY_DEPTH);
    ftl_cache_copy_job_s *job = &stream->copy_job[idx];

    job->cmd_id = cmd_id;
    job->src    = (const BYTE *)src;
    job->batch  = batch;
    job->owner  = owner;
    for (BYTE i = 0U; i < FTL_LBA_PER_PAIR; i++)
    {
        job->ids[i] = ids[i];
    }
    stream->copy_count++;
    return true;
}

/**
 * @brief 把某批次的所有 job 从环里移除，并把命令标 ERROR（FC 按链尾失败结算）
 *
 * @param batch 批次号
 * @note 调用前必须已清 `copy_inflight`（在飞的中止/完成由调用者处理）。
 */
static SSD_CODE_FAST void cache_batch_copy_fail_batch(DWORD batch)
{
    ftl_cache_stream_s *stream = &g_ftl_dev.cache_stream;
    BYTE                kept   = 0U;

    for (BYTE k = 0U; k < stream->copy_count; k++)
    {
        const BYTE            idx = ((stream->copy_head + k) % FTL_CACHE_COPY_DEPTH);
        ftl_cache_copy_job_s *job = &stream->copy_job[idx];

        if (job->batch == batch)
        {
            fc_command_copy_state_set(job->cmd_id, FC_CMD_COPY_ERROR);
            continue;
        }

        const BYTE dst = ((stream->copy_head + kept) % FTL_CACHE_COPY_DEPTH);

        if (dst != idx)
        {
            stream->copy_job[dst] = *job;
        }
        kept++;
    }
    stream->copy_count = kept;
}

/**
 * @brief 取消某批次的全部拷贝（在飞的中止），用于 build/submit 失败回滚
 *
 * @param batch 批次号
 * @note 命令随后由调用者释放；本函数不改命令 copy_state。必须先于 buffer 释放调用。
 */
SSD_CODE_FAST void cache_batch_copy_cancel(DWORD batch)
{
    if (batch == 0U)
    {
        return;
    }

    ftl_cache_stream_s *stream = &g_ftl_dev.cache_stream;

    if (stream->copy_inflight)
    {
        const ftl_cache_copy_job_s *job = &stream->copy_job[stream->copy_head];

        if (job->batch == batch)
        {
            dma_mem_copy_2d_abort(job->owner);
            stream->copy_inflight = false;
        }
    }

    /* 移除本批次剩余 job（不标 ERROR：命令正在被释放）。 */
    BYTE kept = 0U;

    for (BYTE k = 0U; k < stream->copy_count; k++)
    {
        const BYTE            idx = ((stream->copy_head + k) % FTL_CACHE_COPY_DEPTH);
        ftl_cache_copy_job_s *job = &stream->copy_job[idx];

        if (job->batch == batch)
        {
            continue;
        }

        const BYTE dst = ((stream->copy_head + kept) % FTL_CACHE_COPY_DEPTH);

        if (dst != idx)
        {
            stream->copy_job[dst] = *job;
        }
        kept++;
    }
    stream->copy_count = kept;
}

/**
 * @brief 推进异步拷贝：启动队头 / 处理完成与错误
 *
 * @note 由设备级泵每轮调用；拷贝完成 ⇒ 命令 copy_state=READY；失败 ⇒ 整批 ERROR。
 */
SSD_CODE_FAST void cache_batch_copy_step(void)
{
    ftl_cache_stream_s *stream = &g_ftl_dev.cache_stream;

    if (stream->copy_inflight)
    {
        const DWORD now_ms = platform_now_ms();

        if ((now_ms != 0U) && (stream->copy_start_ms != 0U) && ((now_ms - stream->copy_start_ms) > FTL_CACHE_COPY_TIMEOUT_MS))
        {
            /* DMA 挂死：中止并整批失败（不能让 host 写永远挂在这个 LUN 上）。 */
            const ftl_cache_copy_job_s *job = &stream->copy_job[stream->copy_head];

            dma_mem_copy_2d_abort(job->owner);
            const DWORD batch = job->batch;

            stream->copy_inflight = false;
            cache_batch_copy_fail_batch(batch);
            return;
        }

        const ftl_cache_copy_job_s *job = &stream->copy_job[stream->copy_head];
        const dma_nand_state_e      st  = dma_mem_copy_2d_state(job->owner);

        if ((st == DMA_NAND_STATE_BUSY) || (st == DMA_NAND_STATE_IDLE))
        {
            return; /* 在飞 / 结果已被消费 */
        }

        dma_mem_copy_2d_ack(job->owner);

        if (st == DMA_NAND_STATE_DONE)
        {
            fc_command_copy_state_set(job->cmd_id, FC_CMD_COPY_READY);
            stream->copy_inflight = false;
            stream->copy_head     = ((stream->copy_head + 1U) % FTL_CACHE_COPY_DEPTH);
            stream->copy_count--;
        }
        else
        {
            const DWORD batch = job->batch;

            stream->copy_inflight = false;
            cache_batch_copy_fail_batch(batch);
        }
    }

    if ((stream->copy_inflight == false) && (stream->copy_count > 0U))
    {
        const ftl_cache_copy_job_s *job = &stream->copy_job[stream->copy_head];

        if (dma_mem_copy_2d_busy() != false)
        {
            return; /* 另一实例的在飞拷贝：下轮再试 */
        }

        if (fc_buffer_start_page_copy(job->ids, job->src, FTL_LBA_PER_PAIR, job->owner) != false)
        {
            stream->copy_inflight = true;
            stream->copy_start_ms = platform_now_ms();
        }
        else
        {
            cache_batch_copy_fail_batch(job->batch);
        }
    }
}

/**
 * @brief 撤销尚未提交的写窗口：释放命令/pending + 归还已分配的页对。
 *
 * @param ftl 实例。
 * @param b   构建上下文（按 n_cmd / n_pend / n_alloc 逐项回收）。
 */
static SSD_CODE_FAST void cache_write_drop(ftl_ctx_s *ftl, cache_write_build_s *b)
{
    /* 先中止/移除本窗口的异步拷贝，再释放命令与 buffer（否则 DMA 可能写回已释放的槽）。 */
    cache_batch_copy_cancel(b->copy_batch);

    for (BYTE i = 0U; i < b->n_cmd; i++)
    {
        if (b->cmds[i] != NULL)
        {
            fc_command_release(b->cmds[i]->cmd_id);
        }
    }

    for (BYTE i = 0U; i < b->n_pend; i++)
    {
        pend_release_index(ftl->dev->pending, b->pend_idx[i]);
    }

    for (BYTE i = 0U; i < b->n_alloc; i++)
    {
        alc_super_open_rewind_pair(ftl->alloc, FTL_TEMP_HOT);
    }
}

/**
 * @brief 建一个写窗口（N 页）：分配 hot SB 页对、建命令、登记 pending（尚未提交）。
 *
 * @param ftl      实例。
 * @param gi       本窗口归属的组下标。
 * @param lba      窗口起始 LBA（pair 对齐）。
 * @param buffer   窗口源数据（N × 4 KiB）。
 * @param n_pages  窗口页数（1..FTL_CACHE_WRITE_MAX_PAGES）。
 * @param start_seq true = 本窗口是序列首窗口（首条 op49；**1 页窗口同时是首/末页时
 *                  发 op48 END**——末页结论只能由 END 给出，见函数内优先级注释）。
 * @param end_seq   true = 本窗口是序列末窗口（末条 op48）。
 * @param b        出参：本窗口的页对 / 命令 / pending。
 *
 * @return FTL_OK；FTL_AGAIN（页对 / pending / 资源不足，已回滚）；其他建链错误。
 */
static ftl_status_e cache_write_build(const ftl_cache_io_req_s *io_req, BYTE n_pages, BOOL start_seq, BOOL end_seq, cache_write_build_s *b)
{
    ftl_ctx_s *const  ftl    = io_req->ftl;
    const WORD        gi     = io_req->gi;
    const DWORD       lba    = io_req->lba;
    const void *const buffer = io_req->buffer;

    // host 写给后台留资源：持续顺序写会把 FC 命令/desc/buffer 吃成 cmd=0/buf=0
    // ⇒ CP/META/L2P 无法提交 ⇒ confirm park timeout + 已回执写丢失
    // 。页留在组里，下轮重试。
    if (ftl_fc_host_budget_ok_n(n_pages) == false)
    {
        return FTL_AGAIN;
    }

    b->copy_batch = cache_batch_copy_begin(); /* 本窗口异步拷贝批次（失败整批取消） */

    for (BYTE j = 0U; j < n_pages; j++)
    {
        const ftl_status_e alc_st = alc_super_open_alloc_pair(ftl->alloc, ALC_SUPER_ALLOC_HOT, b->pba[j]);

        if (alc_st != FTL_OK)
        {
            if (alc_st == FTL_AGAIN)
            {
                mig_gc_request_urgent(ftl->mig_handle); /* 瞬态：请求 GC 补池 */
            }

            cache_write_drop(ftl, b);
            /* H38：永久失败（如 Closed 列表满）不能伪装成瞬态，否则 drain 会重试到 stall
             * 才报 IO_ERROR（板端 的次生现象）。 */
            const ftl_status_e result = (alc_st == FTL_AGAIN) ? FTL_AGAIN : FTL_ERROR;

            return result;
        }
        b->n_alloc++;

        // 本窗口自己打开了新块（分配到的第一页是 page0）：page0 的写屏障由本序列
        // 承担——成功结算时记 page0_programmed；失败时序列中止、其后页不确认。
        if (pba_to_page(b->pba[j][0]) == 0U)
        {
            ftl->dev->cache_stream.seq.own_page0 = true;
        }

        const DWORD           page_lba = lba + ((DWORD)j * b->lba_step);
        const BYTE           *src      = (const BYTE *)buffer + ((DWORD)j * b->lba_step * FTL_IU_BYTES);
        const ftl_page_cfg_s *cfg      = FTL_PAGE_CFG_DATA(ftl_lba_page(page_lba));

        BYTE              op;
        pend_cache_role_e role;

        // 优先级：**END 高于 FIRST**。1 页窗口同时是首/末页时（块尾 1 页开序列）必须发
        // END：末页的结论由 END 的 FAIL 给出（ftl_cache_write_member_finish）；只发 FIRST
        // 会让该页永远留在未确认 FIFO 里，映射永不应用、后续序列也开不了。
        if ((j + 1U == n_pages) && (end_seq == true))
        {
            op   = OP_TWO_PLANE_PROGRAM_CACHE_END;
            role = PEND_CACHE_ROLE_END;
        }
        else if ((start_seq == true) && (j == 0U))
        {
            op   = OP_TWO_PLANE_PROGRAM_CACHE_FIRST;
            role = PEND_CACHE_ROLE_FIRST;
        }
        else
        {
            op   = OP_TWO_PLANE_PROGRAM_CACHE;
            role = PEND_CACHE_ROLE_INTERMEDIATE;
        }

        /* 页级连续 buffer + 2D DMA（主流形态：host 线性页一次搬进控制器页缓冲）。
         * 连续 run 不可得时退回 FC 自申请 + CPU 拷贝；DMA 失败时同命令退 CPU 拷贝。 */
        fc_buf_id_t      ids[FTL_LBA_PER_PAIR];
        fc_cmd_s        *cmd = NULL;
        ftl_pair_write_s write;

        write.out_cmd   = &cmd;
        write.pba       = b->pba[j];
        write.cw_bitmap = FTL_CACHE_FULL_CW;
        write.operation = op;
        write.cfg       = cfg;

        ftl_status_e st;

        if (fc_buffer_alloc_run(ids, FTL_LBA_PER_PAIR) != false)
        {
            st = ftl_async_write_pair_cmd_with_buffers(&write, ids);

            if (st != FTL_OK)
            {
                fc_buffer_release_run(ids, FTL_LBA_PER_PAIR);
                cache_write_drop(ftl, b);
                return st;
            }

            if (cache_batch_copy_enqueue(ftl, b->copy_batch, cmd->cmd_id, ids, src) != false)
            {
                /* 异步拷贝：完成前 FC 不得 encode（copy_state=PENDING）。 */
                fc_command_copy_state_set(cmd->cmd_id, FC_CMD_COPY_PENDING);
            }
            else if (ftl_cmd_write_data_cw(cmd, src, FTL_CACHE_FULL_CW, true) != FTL_OK)
            {
                /* 队列满回退 CPU 拷贝；失败则整条释放（命令链持有 buffer，一并归还 run）。 */
                fc_command_release(cmd->cmd_id);
                cache_write_drop(ftl, b);
                return FTL_ERROR;
            }
        }
        else
        {
            st = ftl_async_write_pair_cmd(&write, src);

            if (st != FTL_OK)
            {
                cache_write_drop(ftl, b);
                return st;
            }
        }

        b->cmds[j] = cmd;
        b->n_cmd++;

        // 窗口只是一条更长序列的一段：断点末条 END，否则 MORE。
        b->cmds[j]->config.chain = (j + 1U < n_pages) ? FC_CHAIN_MORE : ((end_seq == true) ? FC_CHAIN_END : FC_CHAIN_MORE);

        pend_req_s *pending = pend_alloc(ftl->dev->pending, ftl_cmd_id(b->cmds[j]));

        if (pending == NULL)
        {
            cache_write_drop(ftl, b);
            return FTL_AGAIN;
        }

        pending->owners      = ftl_group_bit(gi);
        pending->op          = PENDING_OP_WRITE_CACHE;
        pending->n_cw        = FTL_LBA_PER_PAIR;
        pending->cw_bitmap   = SSD_FIELD_MASK(FTL_LBA_PER_PAIR);
        pending->lba         = page_lba;
        pending->buffer      = NULL;
        pending->cache_role  = role;
        pending->cache_gen   = ftl->dev->cache_stream.seq.gen;
        pending->retry_count = 0U;

        ftl_pba_plane_copy(pending->new_pba, b->pba[j]);

        // 本命令的 FAIL_CACHE 指向**提交序前一页**：窗口内 j>0 用 j-1；窗口首页在
        // 延续序列时指向上一窗口最后一页（LBA 相邻）。FIRST（op49）前无本序列页，
        // 其 FAILC 只能是上一序列残留 ⇒ 不建结论。
        pending->verdict_valid = (((j > 0U) || (start_seq == false)) && (page_lba >= b->lba_step));
        pending->verdict_lba   = (page_lba >= b->lba_step) ? (page_lba - b->lba_step) : 0U;
        pend_validate(pending);

        b->pend_idx[j] = (BYTE)(pending - ftl->dev->pending->slots);
        b->n_pend++;
    }

    return FTL_OK;
}

/**
 * @brief host 写的 cache 命中尝试
 *
 * 写序列被读序列占用时返回 AGAIN（不回退）；其余不满足即 DECLINED。
 *
 * @param req  读写尝试请求（ftl / gi / lba / buffer / remain / lba_step）
 * @param used 输出：消费的 LBA 数
 * @return OK / DECLINED / AGAIN / ERROR
 */
ftl_cache_write_result_e ftl_cache_write_try(const ftl_cache_io_req_s *io_req, DWORD *used)
{
    ASSERT(io_req != NULL);
    ASSERT(io_req->ftl != NULL);
    ASSERT(used != NULL);

    ftl_ctx_s *const ftl      = io_req->ftl;
    const WORD       gi       = io_req->gi;
    const DWORD      lba      = io_req->lba;
    const DWORD      remain   = io_req->remain;
    const DWORD      lba_step = io_req->lba_step;

    if (ftl_lba_is_pair_aligned(lba) == false)
    {
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED;
    }

    if ((gi >= FTL_GROUP_MAX) || (ftl->dev->pending->groups[gi].used == false))
    {
        return FTL_CACHE_WRITE_DECLINED;
    }

    const pend_group_s *g       = &ftl->dev->pending->groups[gi];
    ftl_cache_seq_s    *seq     = &ftl->dev->cache_stream.seq;
    const BOOL          strided = (lba_step != FTL_LBA_PER_PAIR);

    // 本 host 命令的结束（= 本请求之后仍属于同一命令的 LBA 也在内）：只用于 END 落点。
    const DWORD cmd_end = cache_batch_cmd_end(g, lba, remain);

    // 续序列：方向与接续点必须一致（host 传输段边界不是断点）。
    if (seq->active == true)
    {
        if (seq->kind != FTL_CACHE_SEQ_WRITE)
        {
            /* 读序列占用设备管线：写组等它收尾（门控会挡住普通写），不能回退。 */
            return FTL_CACHE_WRITE_AGAIN;
        }

        if (seq->lba_step != lba_step)
        {
            /* 页条带下不同 die 的 LBA 步长不同：本序列只能在同一步长上续。 */
            seq->close_requested = true;
            return FTL_CACHE_WRITE_AGAIN;
        }

        // `closing` = padding END 已在器件管线里，它就是序列末端：再挂数据窗口会排在
        // pad 之后，末页永远等不到后继 FAIL_CACHE ⇒ 确认步判「无结论」并撤销已编程页
        // 。等 pad 完成、序列真正关闭后再以新序列续写。
        if (seq->closing == true)
        {
            return FTL_CACHE_WRITE_AGAIN; /* 进展由 seq_closing 表达，不计 stall */
        }

        if (seq->next_lba != lba)
        {
            // 续接点不一致：本序列不能再由本窗口续。**不能 abort**——设备序列已
            // 提前回执，未确认页还没结算；交给 service 用 padding END 有序收尾，
            // 本组下轮重试（确定性等待，不计 stall）。
            seq->close_requested = true; /* 进展由 seq_closing 表达（bg_progress 已含） */
            return FTL_CACHE_WRITE_AGAIN;
        }
    }
    else if (ftl->dev->cache_stream.write.active == false)
    {
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED; /* FTL 顺序流检测器未判为顺序写 */
    }

    const BOOL starting = (seq->active == false);

    if ((starting == true) && (ftl_cache_demand_window_check(ftl) != false))
    {
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_AGAIN; /* demand L2P 独立窗口：暂不开新序列 */
    }

    if ((starting == true) && (cache_seq_yield_check(seq) == true))
    {
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_AGAIN; /* 后台让行：本轮不开新序列 */
    }

    // 序列只在 **pair 对齐的 host 段**上开启：段长（16 KiB = 32 LBA）是 pair 的整数倍，
    // 命令起点的对齐相位整条命令不变。起点未对齐时，序列的 next_lba（pair 对齐）与
    // 下一段起点（同相位未对齐）必然对不上；而写序列没有数据页就无法 END ⇒ 不开启，
    // 整段走 wbuf（随机/未对齐写本来也不值得 cache program 序列）。
    if ((starting == true) && (ftl_lba_is_pair_aligned((DWORD)g->lba) == false))
    {
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED;
    }

    // 序列允许 1 页窗口（含开新序列）：Journal 顺序页配额（63 pair）与物理 block
    // （64 页）不同长，块尾 1..3 页必须能开序列才能续上——写 cache program 的
    // 44/48h 每条自带地址，序列跨 block 合法（MT29F4G08 datasheet
    // 「Program Page Cache」节（链接见 `docs/reference/README.md`））。少于 4 页的窗口只有块尾/命令尾两种情况，不增加 START 频次。
    const DWORD min_pages    = 1U;
    const DWORD remain_pages = remain / FTL_LBA_PER_PAIR;

    if ((remain_pages < min_pages) || ((cmd_end - lba) < (min_pages * FTL_LBA_PER_PAIR)))
    {
        if (seq->active == true)
        {
            // 本段没有可续的完整页（命令尾 / 低于最小窗口）：设备序列保持打开，
            // 交给 service 用 padding END 有序收尾；本组下轮重试。
            seq->close_requested = true; /* 进展由 seq_closing 表达（bg_progress 已含） */
            ftl->dev->cache_stream.wb_declines++;
            return FTL_CACHE_WRITE_AGAIN;
        }
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED;
    }

    if ((starting == true) && (wb_is_idle(ftl->wbuf) == false))
    {
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED;
    }

    // 开序列前必须没有**非顺序页**的写确认在飞（wbuf / GC 的普通写）：
    // 顺序页不携带 LBA，普通条目混进来会破坏隐式坐标；等它们确认完再开（下个窗口重试）。
    if ((starting == true) && pend_has_foreign_write(ftl->dev->pending))
    {
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED;
    }

    // 开新序列时要求上一段的 cache program 页全部确认完：新序列的 START 可能需要
    // 刷出旧顺序页（LBA 不连续时），迟到的确认会落到新页、破坏其隐式坐标/容量。
    // 待入账的确认同样算"未排空"（它尚未 append，LBA 也未知先后）。
    if ((starting == true) && ((seq->write.count != 0U) || (seq->write_inflight != 0U) || (pend_find_op(ftl->dev->pending, PENDING_OP_WRITE_CONFIRM, NULL) == true)))
    {
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED;
    }

    // 余量用 cache 序列专用口：新块允许由本序列自己打开（page0 由本序列写），
    // 从而消掉「每个 block 边界回退 wbuf、wbuf 再开块」的写放大。
    const DWORD room = alc_super_open_room_seq(ftl->alloc, FTL_TEMP_HOT, (seq->active == true) && (seq->own_page0 == true));

    if (room == 0U)
    {
        if (seq->active == true)
        {
            // 当前 block 已被关闭/写满：本窗口无法续。写序列已提前回执 ⇒ **不能
            // abort**；请 service 用 padding END 收尾（padding 自己会开新块）。
            seq->close_requested = true; /* 进展由 seq_closing 表达（bg_progress 已含） */
            ftl->dev->cache_stream.wb_declines++;
            return FTL_CACHE_WRITE_AGAIN;
        }
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED;
    }

    // 新序列：先把 Journal 当前页刷出并切到一张空白顺序页（END → 元数据落盘 →
    // 新 START 的落盘次序；顺序序列占用每个 plane 的 cache 寄存器期间元数据写会被
    // 门控挡住，所以元数据只能在序列边界落盘）。
    if (starting == true)
    {
        seq->own_page0 = false; /* 新序列：page0 归属由本窗口的分配结果决定 */

        // 顺序 Journal 页只服务单 die 的连续 LBA 流；page 条带下同一 die 的页有
        // 步长，确认时走通用页（显式 LBA），开序列不再切顺序页。
        if (strided == false)
        {
            // 预留量 = 首窗口实际页数（≤4，且不超过本块余量）；按 4 页预留会在块尾
            // 把还有空间的 Journal 页提前刷掉。
            const DWORD first_pages = (room < FTL_CACHE_WRITE_MAX_PAGES) ? room : FTL_CACHE_WRITE_MAX_PAGES;

            if (jrn_seq_begin(ftl->journal, lba, (WORD)(first_pages * FTL_LBA_PER_PAIR)) == false)
            {
                ftl->dev->cache_stream.wb_declines++;
                return FTL_CACHE_WRITE_DECLINED; /* 页写起不来：本窗口回退 wbuf */
            }
        }
    }

    // 新序列：预加载本窗口覆盖的 L2P region（序列打开后加载读会被门控挡住，
    // 而确认映射需要该 region 就绪）。最多探首/尾两点，覆盖 4 页窗口的跨 region 情况。
    if (starting == true)
    {
        const DWORD probe_last = ((cmd_end - lba) > (FTL_CACHE_WRITE_MAX_PAGES * FTL_LBA_PER_PAIR)) ? (lba + (FTL_CACHE_WRITE_MAX_PAGES * FTL_LBA_PER_PAIR) - 1U) : (cmd_end - 1U);
        DWORD       p0         = NAND_PBA_INVALID;
        DWORD       p1         = NAND_PBA_INVALID;

        const ftl_status_e s0 = l2p_read_owner(lba, &p0);
        const ftl_status_e s1 = l2p_read_owner(probe_last, &p1);

        // 顺序流**跨 region** 的配套：把下一个全局 region 也在 START 前加载。
        // 序列期间 L2P 加载被门控，只能在开序列前做；一段序列 ≤ JSEG 页容量
        // （63 pair < 64 pair/region）⇒ 最多跨一个 region，预加载一个就够。
        // 预加载失败/被驱逐时，窗口末的 lookahead 仍会照常 END（安全降级）。
        const DWORD next_region = lba_next_region_base(lba);

        if ((next_region != FTL_LBA_INVALID) && (next_region < FTL_LBA_MAX))
        {
            // **best-effort 预取**（l2p_region_prefetch 自带节流：thrashing / 在飞上限 /
            // FC 预算；不踢脏行写回、不挤 host load）。L2P region 是全局键空间，
            // 不能按当前 data die 过滤。
            cache_prefetch_region(lba_to_global_region(next_region));
        }

        if ((s0 == FTL_AGAIN) || (s1 == FTL_AGAIN))
        {
            // 只认**在飞命令**（启动失败 ≠ 有进展）
            ftl->dev->flags.l2p_defer = cache_any_inflight(lba);
            ftl->dev->cache_stream.wb_declines++;
            return FTL_CACHE_WRITE_AGAIN;
        }
    }

    // 窗口 = min(组剩余, 命令剩余, block 剩余, 窗口上限, 确认 FIFO 余量, 顺序页可用)。
    DWORD n_pages = remain_pages;

    if (n_pages > ((cmd_end - lba) / FTL_LBA_PER_PAIR))
    {
        n_pages = (cmd_end - lba) / FTL_LBA_PER_PAIR;
    }
    if (n_pages > room)
    {
        n_pages = room;
    }
    if (n_pages > FTL_CACHE_WRITE_MAX_PAGES)
    {
        n_pages = FTL_CACHE_WRITE_MAX_PAGES;
    }

    // Journal 顺序页可用空间：页可以跨 host 命令续用，**页满才是主动断点**
    // （508 条按整 pair 用到 504 条 = 63 pair ≈252 KiB）。
    // ⚠ 必须减去**在飞未确认页**的条目：`current_entry` 只计已 append 的条目，
    // 确认滞后于提交；不减就会把页算满后再追加，触发序列期间的页刷被门控
    // （确认待入账 / 1 s 中止）。每个在飞页确认时追加 FTL_LBA_PER_PAIR 条。
    // 在飞 = 已进页表（write.count）+ 已下发未完成（write_inflight）。页在**完成时**才进
    // 页表（早回执），只减 write.count 会把还在编程的页当成"没有"，窗口就会被放大到
    // 超过环深/顺序页容量——完成后集中入表即溢出（环满 ASSERT / 顺序页超发）。
    const DWORD write_pages_pending = seq->write.count + seq->write_inflight;
    DWORD       page_usable         = 0U;
    DWORD       page_room_pairs     = 0U;

    if (strided == false)
    {
        const DWORD page_free = jrn_seq_room(ftl->journal);
        const DWORD inflight  = write_pages_pending * FTL_LBA_PER_PAIR;

        page_usable     = (page_free > inflight) ? (page_free - inflight) : 0U;
        page_room_pairs = page_usable / FTL_LBA_PER_PAIR;

        if (n_pages > page_room_pairs)
        {
            n_pages = page_room_pairs;
        }
    }
    else
    {
        // 通用 Journal 页：一个在飞环最多 FTL_CACHE_SEQ_RING 页（16×8=128 条），
        // 单页容量 508 条；容量不足由确认路径的 jrn_reserve 背压收敛。
        if (n_pages > FTL_CACHE_SEQ_RING)
        {
            n_pages = FTL_CACHE_SEQ_RING;
        }
    }

    const BYTE ring_free = (write_pages_pending < FTL_CACHE_SEQ_RING) ? (BYTE)(FTL_CACHE_SEQ_RING - write_pages_pending) : 0U;

    if (n_pages > ring_free)
    {
        n_pages = ring_free;
    }

    if (n_pages < min_pages)
    {
        if (starting == false)
        {
            /* 没有可下发数据页时不能只返回 AGAIN：确认 FIFO 满（write.count+inflight 达
             * FTL_CACHE_SEQ_RING）或 Journal 顺序页无空间后，旧页的 FAILC 证明必须靠
             * **后续 cache 命令 / padding END** 推进；只等完成泵会形成环形等待——
             * 组等 ring 空，ring 等下一命令，idle guard 又因组仍 issuing 不请求收尾。
             * 这里显式请求 padding END，让旧页走完证明后组再继续。 */
            if (n_pages == 0U)
            {
                seq->close_requested = true;
            }
            ftl->dev->cache_stream.wb_declines++;
            return FTL_CACHE_WRITE_AGAIN; /* 确认 FIFO 满：等完成泵结算 */
        }
        ftl->dev->cache_stream.wb_declines++;
        return FTL_CACHE_WRITE_DECLINED;
    }

    while ((n_pages > min_pages) && (cache_batch_budget_is_sufficient(ftl, n_pages) == false))
    {
        n_pages--;
    }

    if (cache_batch_budget_is_sufficient(ftl, n_pages) == false)
    {
        const ftl_cache_write_result_e result = (starting != false) ? FTL_CACHE_WRITE_DECLINED : FTL_CACHE_WRITE_AGAIN;

        return result;
    }

    // 断点：**Journal 顺序页写满** / D4 / 命令尾不足一个 pair（尾 1..7 LBA 只能走普通写，
    // 用 cmd_remaining 提前在数据页上 END）。**host 传输段、host 命令与物理 block 边界
    // 都不是断点**——写 cache program 的 44/48h 每条自带地址，序列跨 block 合法
    // （MT29F4G08 datasheet「Program Page Cache」节，链接见 docs/reference/README.md）；
    // 窗口按 Open SB 剩余 clamp
    // （一次构建不跨 SB，保 `alc_super_open_rewind_pair` 的回滚前提），下一个窗口由
    // `alloc_pair` 关旧块、开新块后继续同一序列。没有数据页时由 padding END 收尾。
    const DWORD after      = lba + (n_pages * lba_step);
    const DWORD tail_lbas  = (after < cmd_end) ? (cmd_end - after) : 0U;
    // 页满断点：本窗口 + 在飞页之后，顺序页再也放不下一个 pair ⇒ 主动 END。
    const BOOL page_end    = (strided == false) && ((page_usable - (n_pages * FTL_LBA_PER_PAIR)) < FTL_LBA_PER_PAIR);
    // 页条带下每次只下发同一 die 的连续页：窗口吃完整段就收尾，下一段重新 START。
    const BOOL die_run_end = strided && (n_pages == remain_pages);
    BOOL       end_seq     = ((seq->break_requested == true) || (page_end == true) || (die_run_end == true) ||
                    ((tail_lbas > 0U) && (tail_lbas < FTL_LBA_PER_PAIR)));

    // 跨 block 续写准入：本窗口吃完当前 SB 时，下一个窗口必须开得出新块。否则序列会停在
    // 「设备序列打开、没有可提交的数据页」——门控挡住 GC，padding END 也无页可分配
    // （盘满例外会中止一条**已回执**的序列）。此时按旧语义在本窗口
    // 最后一页 END，把设备序列关掉再让 GC 跑。
    if ((n_pages == room) && (alc_super_is_openable(ftl->alloc, ALC_SUPER_ALLOC_HOT) == false))
    {
        end_seq = true;
    }

    // 顺序页预留：失败 ⇒ 本窗口 END（序列收尾后刷页能跑，待入账的确认才能推进）。
    _Static_assert((FTL_CACHE_WRITE_MAX_PAGES * FTL_LBA_PER_PAIR) < JRN_SEG_ENTRIES_PER_PAGE, "journal seq window must fit one page");

    if ((strided == false) && (jrn_seq_reserve(ftl->journal, (WORD)(n_pages * FTL_LBA_PER_PAIR)) == false))
    {
        end_seq = true;
    }

    // 断点 lookahead：下一窗口覆盖的 L2P region 不驻留 ⇒ 本窗口 END，让下一窗口以
    // 新序列预加载（序列打开时不能起加载读）。与读路径的 lookahead 同源。
    // `lba_routes_to` 在这里是**写策略**判据：写数据 die 由条带策略决定；读路径按
    // L2P PBA 的 die 判定（route 2），两者不可互换。
    if (end_seq == false)
    {
        const DWORD next_last = ((cmd_end - after) > (FTL_CACHE_WRITE_MAX_PAGES * FTL_LBA_PER_PAIR)) ? (after + (FTL_CACHE_WRITE_MAX_PAGES * FTL_LBA_PER_PAIR) - 1U) : (cmd_end - 1U);

        if ((lba_routes_to(after, ftl->topo) == false) || (cache_l2p_resident(after) == false) ||
            (cache_l2p_resident(next_last) == false))
        {
            end_seq = true;
        }
    }

    cache_write_build_s b;

    memset(&b, 0, sizeof(b));
    b.lba_step = lba_step;

    const BYTE   page_cnt = (BYTE)n_pages; /* n_pages ≤ FTL_CACHE_WRITE_MAX_PAGES（窄化在入口已界） */
    ftl_status_e st       = cache_write_build(io_req, page_cnt, starting, end_seq, &b);

    if (st == FTL_OK)
    {
        // 记账必须早于 submit：完成可能在本轮 drain 之后立刻被泵处理。
        for (BYTE j = 0U; j < b.n_pend; j++)
        {
            pend_group_add_subop(ftl->dev->pending, gi);
        }
        // 在飞成员数：完成入口（ftl_cache_write_member_finish）逐个递减，flush 屏障与
        // 「开新序列」都等它归零。页在完成时才进页表，这个计数补上「已下发未完成」的洞。
        ftl->dev->cache_stream.seq.write_inflight = (BYTE)(ftl->dev->cache_stream.seq.write_inflight + b.n_pend);

        // 序列所有者通道：门控对本批旁路（其他提交会被延迟并置 break_requested）。
        const BOOL owner_prev = ftl->dev->cache_stream.seq.owner_submit;

        ftl->dev->cache_stream.seq.owner_submit = true;
        st                                      = ftl_op_submit_batch(b.cmds, b.n_cmd, FTL_OP_HOST_IO, NULL);
        ftl->dev->cache_stream.seq.owner_submit = owner_prev;

        if (st != FTL_OK)
        {
            ftl->dev->cache_stream.seq.write_inflight = (BYTE)(ftl->dev->cache_stream.seq.write_inflight - b.n_pend);

            for (BYTE j = 0U; j < b.n_pend; j++)
            {
                pend_release_index(ftl->dev->pending, b.pend_idx[j]);
                pend_group_drop_subop(ftl->dev->pending, gi);
            }
            for (BYTE j = 0U; j < b.n_cmd; j++)
            {
                fc_command_release(b.cmds[j]->cmd_id);
            }
            for (BYTE j = 0U; j < b.n_alloc; j++)
            {
                alc_super_open_rewind_pair(ftl->alloc, FTL_TEMP_HOT);
            }
        }
    }

    if (st != FTL_OK)
    {
        const ftl_cache_write_result_e result = (st == FTL_AGAIN) ? FTL_CACHE_WRITE_AGAIN : FTL_CACHE_WRITE_ERROR;

        return result;
    }

    // 页在**完成**时进入「已编程页表」（ftl_cache_write_member_finish，早回执）——
    // 提交时**不**压 pending 下标：页在完成时入表。

    if ((end_seq == true) && (seq->break_requested == true))
    {
        ftl->dev->cache_stream.seq_breaks++; /* D4：后台/其他提交触发的断点 */
    }

    seq->kind     = FTL_CACHE_SEQ_WRITE;
    seq->die      = ftl->die;
    seq->owner_gi = gi;
    seq->next_lba = after;
    seq->lba_step = lba_step;
    seq->idle_ms  = 0U;

    if (starting == true)
    {
        seq->draining = false;
        ftl->dev->cache_stream.wb_starts++;
    }

    if (page_end == true)
    {
        ftl->dev->cache_stream.wb_page_ends++; /* 观测：约每 63 pair / 252 KiB 一次 */
    }

    if (end_seq == true)
    {
        seq->active          = false;
        seq->break_requested = false;
        seq->own_page0       = false; /* 序列结束：下一段重新判定 page0 归属 */
    }
    else
    {
        seq->active = true;
    }

    ftl->dev->cache_stream.wb_batches++;
    ftl->dev->cache_stream.wb_pages += n_pages;
    *used = n_pages * FTL_LBA_PER_PAIR;
    return FTL_CACHE_WRITE_OK;
}
