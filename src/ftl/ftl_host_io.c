/*
 * ftl_host_io.c — host I/O 提交 / group drain / 子操作下发 / 完成入口
 *
 * 职责：
 *   · host 读 / 写请求的入口校验、建组与快路径下发（读/写各自入口）；
 *   · 一个完成组 → 多个 FC 子操作的拆分与连续下发（读/写各自组泵与子操作）；
 *   · FC 完成入口：按 {读,写}×{成功,失败} 结算子操作并推进组聚合；
 *   · 顺序流检测与 L2P 预取（host 读路径）。
 *
 * 关键机制：
 *   · 进度单位是 LBA 偏移（g->next / g->total），子操作数由 read/write group pump 现场决定；
 *   · 三态返回：FTL_OK / FTL_AGAIN（瞬态背压，下轮补发）/ FTL_ERROR（映射损坏等永久失败）；
 *   · group pump 的 stall 判据只认「有确定完成时刻的进展」，预算耗尽才判真卡死；
 *   · 顺序流检测器决定 cache 读/写序列能否开启；预取用 generation 防重入失效。
 *
 * 与其他模块：
 *   · 上游：HIL request / controller 调 ftl_submit_read|write；ftl_sched 调 ftl_host_group_drain（分派到 read/write group pump）；
 *   · 下游：pending（组/子操作账本）、fc_interface（命令池 / 建链）、wbuf / cache_batch
 *     （写打包 / cache 序列）、l2p_cache（映射与预取）；
 *   · 完成路径：FC → ftl_op_drain → ftl_host_io_op_callback → read/write complete；成败分支实现在 ftl_confirm.c。
 */

#include "assertion.h"
#include "bbt.h"
#include "cache_batch.h"
#include "fc_interface.h"
#include "ftl.h"
#include "ftl_confirm.h"
#include "ftl_fc_interface.h"
#include "ftl_op.h"
#include "l2p_cache.h"
#include "log.h"
#include "migrate.h"
#include "pending.h"
#include "ssd_compiler.h"
#include "ssd_types.h"
#include "timer.h"
#include "wbuf.h"

/* 写失败透明重试次数上限（H4：只重试一次覆盖「遇到一个新坏块」；第二次仍失败
 * 说明介质 / 通道有问题，如实返回 IO_ERROR，不掩盖故障）。 */
#define FTL_WRITE_RETRY_MAX (1U)

/* 组泵坐标宏。参数允许重复展开，调用点只传简单局部变量/常量（H42）。
 * 同型强转不写；指针算术保留唯一必要的 (BYTE *) 转换。
 * 前置：DIE_MAX > 0、run_page < page_end、remain > 0、group_start <= end。 */
#define FTL_PAIR_PAGE_BEGIN(lba) ((lba) / FTL_LBA_PER_PAIR)

#define FTL_PAIR_PAGE_END(end) (((end) + FTL_LBA_PER_PAIR - 1U) / FTL_LBA_PER_PAIR)

#define FTL_PAIR_PAGE_BASE(page) ((page)*FTL_LBA_PER_PAIR)

#define FTL_DIE_FIRST_PAGE(page_start, die) ((page_start) + (((die) + DIE_MAX - ((page_start) % DIE_MAX)) % DIE_MAX))

#define FTL_PAIR_WINDOW_LBA(page, group_start) ((((page)*FTL_LBA_PER_PAIR) < (group_start)) ? (group_start) : ((page)*FTL_LBA_PER_PAIR))

#define FTL_PAIR_PAGE_END_LBA(page, group_end) ((((page)*FTL_LBA_PER_PAIR + FTL_LBA_PER_PAIR) > (group_end)) ? (group_end) : ((page)*FTL_LBA_PER_PAIR + FTL_LBA_PER_PAIR))

#define FTL_PAIR_WINDOW_COUNT(remain) (((remain) >= FTL_LBA_PER_PAIR) ? FTL_LBA_PER_PAIR : (remain))

#define FTL_PAIR_WINDOW_BUFFER(base, run_lba, group_start) ((BYTE *)(base) + (((run_lba) - (group_start)) * FTL_IU_BYTES))

#define FTL_DIE_PAGES_LEFT(page_end, run_page) ((((page_end)-1U - (run_page)) / DIE_MAX) + 1U)

#define FTL_DIE_NEXT_PAGE(run_page) ((run_page) + DIE_MAX)

/* 文件级变量 */
static log_ratelimit_s s_cache_rd_err_log; /* cache 读命令失败（1 s） */

static log_ratelimit_s s_lost_log; /* 降级 region 读错误（5 s） */

static log_ratelimit_s s_nospace_log; /* 无空间归因（5 s） */

static log_ratelimit_s s_subop_fail_log; /* subop 永久失败（5 s） */

/* ── stream ── */

/**
 * @brief 复位一个方向的顺序流检测器。
 *
 * @param det 检测器（cache_stream.read / cache_stream.write）
 */
static void host_stream_reset(ftl_stream_det_s *det)
{
    det->last_end = FTL_LBA_INVALID;
    det->run      = 0U;
    det->active   = false;
}

/**
 * @brief 按本请求更新顺序流检测器：只有与上一请求**首尾相接**才累计。
 *
 * @param det   检测器
 * @param lba   本请求起始 LBA
 * @param count 本请求 LBA 数
 *
 * @note run 在达到阈值后不再累加（只判 ≥ 阈值，避免长会话回绕）。
 */
static void host_stream_note(ftl_stream_det_s *det, DWORD lba, DWORD count)
{
    if (det->last_end == lba)
    {
        if (det->run < FTL_STREAM_MIN_LBAS)
        {
            det->run += count;
        }
    }
    else
    {
        det->run = count;
    }

    det->last_end = lba + count;
    det->active   = (det->run >= FTL_STREAM_MIN_LBAS);
}

/* ── seq ── */

/**
 * @brief 复位顺序读检测状态，并使已算出的预取计划失效。
 *
 * @param ftl 实例（cache_stream 的预取字段由本函数更新）
 *
 * @note 写 / flush / trim 入口显式调用：它们会打断顺序读流。
 */
void ftl_seq_reset(ftl_ctx_s *ftl)
{
    ftl->dev->cache_stream.prefetch_last_end = FTL_LBA_INVALID; /* 与 stream 检测器同一空哨兵 */
    ftl->dev->cache_stream.prefetch_run      = 0U;
    ftl->dev->cache_stream.prefetch_valid    = false;
    ftl->dev->cache_stream.prefetch_target   = 0U;
    ftl->dev->cache_stream.prefetch_generation++;
}

/**
 * @brief 只更新检测状态并算出预取目标，不在这里起加载（host 读应先拿资源）。
 *
 * @param ftl 实例（检测字段与 seq_prefetch_target 由本函数更新）
 * @param req 刚受理的读请求（只读 lba / count）
 */
static void host_seq_note_read(ftl_ctx_s *ftl, const ftl_io_req_s *req)
{
    ftl->dev->cache_stream.prefetch_generation++;
    ftl->dev->cache_stream.prefetch_valid = false;

    if (ftl->flush.active || ftl->trim.active || ftl->dev->flags.bg_suspend)
    {
        ftl_seq_reset(ftl);
        return;
    }

    const DWORD lba   = req->lba;
    const DWORD count = req->count;

    if ((ftl->dev->cache_stream.prefetch_run != 0U) && (lba == ftl->dev->cache_stream.prefetch_last_end))
    {
        ftl->dev->cache_stream.prefetch_run++;
    }
    else
    {
        ftl->dev->cache_stream.prefetch_run = 1U;
    }

    ftl->dev->cache_stream.prefetch_last_end = lba + count;

    if (ftl->dev->cache_stream.prefetch_run > ftl->dev->cache_stream.prefetch_run_max)
    {
        ftl->dev->cache_stream.prefetch_run_max = ftl->dev->cache_stream.prefetch_run;
    }

    if (ftl->dev->cache_stream.prefetch_run < FTL_SEQ_PREFETCH_MIN_RUN)
    {
        return;
    }

    const DWORD last         = lba + count - 1U;
    const DWORD last_region  = lba_to_global_region(last);
    const DWORD first_region = lba_to_global_region(lba);
    const DWORD used         = (DWORD)lba_to_entry(last) + 1U;
    const BOOL  cross_region = (last_region > first_region);
    const BOOL  near_end     = (used + FTL_SEQ_PREFETCH_AHEAD_LBAS) >= L2P_ENTRIES_PER_REGION;

    if ((cross_region == false) && (near_end == false))
    {
        return;
    }

    // 下一个全局 region（与 cache 序列跨 region 预加载共用同一坐标推导）。
    const DWORD target_lba = lba_next_region_base(last);

    if ((target_lba == FTL_LBA_INVALID) || (target_lba >= FTL_LBA_MAX))
    {
        return; /* 只预取主机可见的 region；L2P 键空间由所有 data die 共享 */
    }

    ftl->dev->cache_stream.prefetch_target = lba_to_global_region(target_lba);
    ftl->dev->cache_stream.prefetch_valid  = true;
}

/**
 * @brief drain 之后执行预取；若 on_complete 重入更新过检测器，generation 变化即放弃。
 *
 * @param ftl 实例
 * @param generation 调用者记录的检测代次（与 ftl->dev->cache_stream.prefetch_generation 不等即放弃）
 */
static void host_seq_prefetch_pending(ftl_ctx_s *ftl, DWORD generation)
{
    if ((generation != ftl->dev->cache_stream.prefetch_generation) || (ftl->dev->cache_stream.prefetch_valid == false))
    {
        return;
    }

    const DWORD target                    = ftl->dev->cache_stream.prefetch_target;
    ftl->dev->cache_stream.prefetch_valid = false;

    if (ftl->flush.active || ftl->trim.active || ftl->dev->flags.bg_suspend)
    {
        return;
    }

    SSD_DISCARD(l2p_region_prefetch(ftl->cache, target));
}

/* ── host_group ── */

/**
 * @brief drain 判卡死时的现场转储（调用点已限流）。
 *
 * why：「no progress」只是症状，真正没回来的资源可能是序列状态 / Journal 页写或擦 /
 * wbuf 忙 / pending 池 / 分配器 Open SB / FC 资源池中的任意一个。常规 `info` 只有
 * 计数，看不到哪一项卡着；把这几项一起打出来，下一次复现就能直接归因。
 *
 * @param ftl 实例
 * @param gi  被判定卡死的组
 *
 * @note 只读状态，不改任何记录。拆三行保证单行不超日志缓冲。
 */
static void SSD_CODE_FAST __attribute__((noinline)) host_group_stall_dump(const ftl_ctx_s *ftl, WORD gi)
{
    const ftl_cache_seq_s *seq = &ftl->dev->cache_stream.seq;
    const jrn_handle_s    *jrn = &ftl->journal->handle;

    LOGE(LOG_TAG_FTL "stall: seq kind=%d act=%d drain=%d close=%d brk=%d wr=%hu next=%lu\r\n", seq->kind, seq->active, seq->draining, seq->close_requested, seq->break_requested, seq->write.count, seq->next_lba);

    LOGE(LOG_TAG_FTL "stall: jrn phase=%d erase=%d full=%d kind=%d ent=%hu seq=%lu jf=%lu\r\n", jrn->job.phase, jrn->job.need_erase, jrn->state.ring_full, jrn->state.page_kind, jrn->state.current_entry, jrn->state.sequence_counter, jrn_page_writes(ftl->journal));

    {
        fc_resource_stats_s rs;
        WORD                fpmin = 0U;

        memset(&rs, 0, sizeof(rs));
        SSD_DISCARD(fc_resource_stats_get(&rs));

        // per-plane 最小空闲块数（成对分配看的是最饿的那个 plane）。
        for (BYTE p = 0U; p < PLANE_NUM; p++)
        {
            const WORD c = alc_free_get_count(ftl->alloc, p);

            if ((p == 0U) || (c < fpmin))
            {
                fpmin = c;
            }
        }

        LOGE(LOG_TAG_FTL "stall: gi=%hu next=%lu/%lu wb_busy=%d pend=%hu free=%hu fpmin=%hu sb_open=%d np=%hhu p0=%02hhx fc cmd=%hu/%u desc=%hu/%u buf=%hu/%u sq=%hu/%u cq=%hu/%u\r\n", gi, ftl->dev->pending->groups[gi].next, ftl->dev->pending->groups[gi].total, (wb_is_idle(ftl->wbuf) == false), pend_slot_count(ftl->dev->pending), ftl->alloc->free_count, fpmin, ftl->alloc->hot_sb.is_open, ftl->alloc->hot_sb.next_page, ftl->alloc->hot_sb.page0_programmed, rs.command_used, FC_COMMAND_POOL_DEPTH, rs.descriptor_used, FC_DESCRIPTOR_POOL_DEPTH, rs.buffer_used, FC_BUFFER_POOL_DEPTH, rs.sq_used, FC_SQ_DEPTH, rs.cq_used, FC_CQ_DEPTH);
    }
}

/**
 * @brief 读子操作：查 L2P、按 (物理 plane, 页) 分组，下发一个 FC 读命令。
 *
 * @param ftl 实例
 * @param gi 组下标
 * @param internal_lba **全局** host LBA（扇区号，数据通路全程用全局 LBA，不预转 local）
 * @param buffer 数据缓冲
 * @param n_cw 入参兼出参（本轮最多可消费 / 实际消费的 LBA 数）
 *
 * @return FTL_OK    已下发（未映射读可同步零填完成，不进 outstanding）
 *         FTL_AGAIN 瞬态背压（命令 / desc / buffer 池满、SQ 满、pending 表满）
 *         FTL_ERROR 永久失败（映射表损坏）
 *
 * @note 一个子操作不跨 pair 窗口；逐 LBA 查 L2P，未映射或同 plane 换了页即收缩。
 *       首个 LBA 未映射时同步零填 1 个 LBA 并消费它；wbuf 命中的 LBA 直接取
 *       写缓冲，避免读到尚未编程的陈旧映射。
 */
static ftl_status_e host_read_subop_issue(ftl_ctx_s *ftl, WORD gi, DWORD internal_lba, void *buffer, BYTE *n_cw)
{
    // 夹到 pair 窗口：一个子操作不跨窗口（窗口内最多两个 plane 段、每段一个页）。
    // 读路径没有写专用逻辑；窗口夹取与写路径各自保留一份，避免共享方向函数。
    BYTE n;
    {
        const DWORD window_end = ftl_lba_pair_base(internal_lba) + FTL_LBA_PER_PAIR;
        const BYTE  avail      = (window_end - internal_lba);

        n = (*n_cw < avail) ? *n_cw : avail;
    }

    // 命中写缓冲：该 LBA 尚未编程，从缓冲取（否则会读到陈旧 L2P 映射）。同步完成、
    // 消费 1 个 LBA（不进 outstanding）。
    if (wb_read(ftl->wbuf, internal_lba, buffer))
    {
        *n_cw = 1U;
        return FTL_OK;
    }

    DWORD pba[PLANE_NUM];
    for (BYTE i = 0U; i < PLANE_NUM; i++)
    {
        pba[i] = NAND_PBA_INVALID; /* 未覆盖的 plane 保持 INVALID（见 pend_req_s.new_pba 约定） */
    }

    DWORD cw_bitmap = 0U; /* flat：bit = plane*CW_NUM + cw */
    {
        // 逐 LBA 查 L2P 并按 (物理 plane, 页) 分组。收缩条件：
        // · 该 LBA 仍在写缓冲里（未编程）—— 本 LBA 不进本子操作（下一轮从缓冲取）
        // · 未映射（INVALID）—— 本 LBA 不进本子操作（下一轮单独处理）
        // · region 尚未就绪（异步加载在飞）—— 本子操作到此为止，下轮再来
        // · 同 plane 但换了页 —— 一条命令每 plane 只能一个页，装不下
        // · 非法 PBA / 物理 plane ≠ LBA 的 plane 位 —— 映射表损坏 → FTL_ERROR
        BYTE k;
        BOOL l2p_again = false; /* 本轮是否因 L2P 值不可用而中断（≠ 未映射） */

        for (k = 0U; k < n; k++)
        {
            const DWORD l = (internal_lba + k);
            DWORD       p = NAND_PBA_INVALID; /* 越界（FTL_ERROR）保持此值 = 未映射 */

            if (wb_has_lba_any(l))
            {
                break; /* 还在写缓冲（未编程）：收缩到此为止，下一轮同步从缓冲取 */
            }

            // cache 写序列里**已编程、尚未确认**的页：L2P 仍是旧映射，必须读刚编程的
            // 页。命中即用它的 PBA，跳过 L2P。
            if (ftl_cache_write_lookup(ftl, l, &p) == false)
            {
                // 已判失败、撤销还没走完的页：L2P 可能仍指着编程失败的 PBA
                // ⇒ 必须报错，不能把它的内容当数据返回。
                if (ftl_cache_write_lba_is_failed(ftl, l) == true)
                {
                    LOGE_RL(&s_lost_log, LOG_TAG_FTL "rd lba=%lu: cache page failed (FAIL_CACHE) — IO_ERROR", l);
                    return FTL_ERROR;
                }

                // ⚠ 三态：FTL_AGAIN = region 未驻留（已起异步加载）。**必须**与
                // "未映射"（FTL_OK + INVALID）分清——把前者当后者会让 host 读到假数据。
                // FTL_ERROR 仅越界，此时 p 保持 INVALID。
                if (l2p_read_owner(l, &p) == FTL_AGAIN)
                {
                    // ⚠ 「进展」只认**在飞命令**：加载可能**启动失败**（无空闲行 / 提交被拒），
                    // 此时若宣称"在飞"，drain 的 stall 检测会永久失效，形成环形等待
                    // 。主流判据 = 队列/完成模型：没有在飞命令就没有确定完成时刻。
                    const l2p_cache_s *ocache = l2p_cache_owner(l);

                    ftl->dev->flags.l2p_defer = (ocache != NULL) && l2p_cache_any_inflight(ocache);
                    l2p_again                 = true; /* 值不可用：不得按「未映射」处理 */
                    break;                            /* 本子操作到此为止；已凑到的 k 个 LBA 照常下发 */
                }
            }

            if (p == NAND_PBA_INVALID)
            {
                break; /* 未映射：收缩到此为止 */
            }

            // 边界不变量（fc.c 的 fc_poll_fill_queue 靠它）：**进 FC 的 PBA 必须合法**。
            // L2P 条目既不是 NAND_PBA_INVALID 又不是合法 PBA ⇒ 映射表已损坏（介质 bit rot、
            // 半编程页被 ECC「纠」过、跨介质格式复用旧页）。**必须在此拦下**：
            // pba_to_die 会把越界位当 die 字段，放行即让 FC 按它直接索引
            // suspended[][][]（栈越界写）；且坏 PBA 还会经 pba_to_paa 掩位后建出一条
            // 读**别的物理页**的 desc 链——静默读到错误数据。
            // 这是**数据**损坏而非编程错误 ⇒ 报错返回（不 ASSERT），由 drain 把本组标
            // IO_ERROR 交给 host，不 brick 设备。
            if (pba_is_valid(p) == false)
            {
                LOGE(LOG_TAG_FTL "rd lba=%lu: L2P entry 0x%08lx is not a valid PBA\r\n", l, p);
                return FTL_ERROR;
            }

            // page 条带不变式：该 LBA 的 PBA 必须属于本窗口的 data die。跨 die 的
            // 映射只可能来自旧介质格式 / bit rot；放行会让 FC 去另一个 die 读页，
            // 组归属与数据来源分叉。
            if (pba_to_die(p) != ftl->die)
            {
                LOGE(LOG_TAG_FTL "rd lba=%lu: pba die %hhu != data die %hhu\r\n", l, pba_to_die(p), ftl->die);
                return FTL_ERROR;
            }

            BYTE  pl = pba_to_plane(p);
            DWORD pg = pba_page(p);

            // CW 级映射的结构不变量：**物理 plane == LBA 的 plane 位**。
            // 违反 ⇒ FC 侧 desc->meta（由**物理** plane/cw 铸出）还原出的扇区 LBA 不是
            // 这一条，读校验必挂 META_ERROR；且位图段（按 plane 位算）与 paa 的 plane 位
            // 会分叉 ⇒ 空链。写路径由构造保证（新页从 pair 取），读路径在此拦下。
            // 属映射表损坏（旧介质格式 / bit rot），不是编程错误。
            if (pl != ftl_lba_plane(l))
            {
                LOGE(LOG_TAG_FTL "rd lba=%lu: plane mismatch pba=0x%08lx\r\n", l, p);
                return FTL_ERROR;
            }

            if ((pba[pl] != NAND_PBA_INVALID) && (pba_same_page(pba[pl], p) == false))
            {
                break; /* 同 plane 跨页：本子操作到此为止，余下交给下一轮 */
            }

            const BYTE cw = ftl_lba_cw(l);

            pba[pl] = pg;
            cw_bitmap |= ftl_cw_bit(pl, cw);
        }

        if (k == 0U)
        {
            // 首 LBA 的值不可用（region 加载在飞，**或加载启动失败**）⇒ 本轮无进展，返背压。
            // ⚠ 必须**先**判这一条：把"还不知道"当成"未映射"会给 host 填一页零。
            // 启动失败时没有在飞命令（l2p_defer=false），但它同样不是未映射；持续无进展
            // 由 drain 的 FTL_DRAIN_STALL_MAX 结算成 IO_ERROR，而不是零填。
            if (l2p_again == true)
            {
                return FTL_AGAIN;
            }

            // 降级 L2P region 的未映射不是「合法未映射」：该范围的旧映射已经丢失，
            // 必须报 IO_ERROR，不能零填（静默丢数据）。
            // 回放已恢复的 LBA 有有效 PBA，不会走到这里。
            if (l2p_is_region_degraded(ftl->cache, lba_to_global_region(internal_lba)))
            {
                LOGE_RL(&s_lost_log, LOG_TAG_FTL "rd lba=%lu: mapping lost (degraded L2P region) — IO_ERROR", internal_lba);
                return FTL_ERROR;
            }

            // 首 LBA 未映射：同步返回全零，消费 1 个 LBA（不进 outstanding）。
            // ⚠ 只覆盖**自己**这一个 LBA：相邻 LBA 的映射与它无关，由 drain 下一轮处理。
            memset(buffer, 0, FTL_IU_BYTES);
            *n_cw = 1U;
            return FTL_OK;
        }
        n = k;
    }

    // 本子操作覆盖的 plane 数（决定 operation 码与 plane 段）。
    BYTE nplanes = ftl_cw_bitmap_plane_count(cw_bitmap);

    // 资源次序：**先查 pending 表余量，再配 desc 链**。
    if (pend_slot_count(ftl->dev->pending) >= FTL_PENDING_MAX)
    {
        return FTL_AGAIN;
    }

    // host 读也必须走预算：否则读突发会把给后台留的命令/buffer 吃光。
    if (ftl_fc_host_budget_ok() == false)
    {
        return FTL_AGAIN;
    }

    fc_cmd_s *cmd = ftl_cmd_alloc_class(FC_CMD_CLASS_BG);
    if (cmd == NULL)
    {
        return FTL_AGAIN;
    }
    const fc_cmd_id_t cmd_id = cmd->cmd_id;

    cmd->config.operation   = ftl_plane_read_op(nplanes);
    cmd->config.multi_plane = ftl_plane_multi_field(nplanes);
    cmd->config.cw_count    = CW_NUM - 1U;
    cmd->config.crc         = FC_CRC_ENABLE;
    cmd->config.random      = FC_RANDOM_ENABLE;
    cmd->config.ldpc        = FC_ECC_MODE_NORMAL;
    cmd->config.chain       = FC_CHAIN_END;
    cmd->config.page_type   = FC_PAGE_TYPE_LP;
    cmd->meta               = ftl_lba_pair_base(internal_lba);

    ftl_status_e ret = ftl_cmd_build_ppa_pair_cw(cmd, pba, cw_bitmap);
    if (ret != FTL_OK)
    {
        fc_command_release(cmd_id);
        return ret;
    }

    pend_req_s *pending = pend_alloc(ftl->dev->pending, cmd_id);

    if (pending == NULL)
    {
        fc_command_release(cmd_id);
        return FTL_AGAIN;
    }

    pending->owners    = ftl_group_bit(gi);
    pending->op        = PENDING_OP_READ;
    pending->n_cw      = n;
    pending->cw_bitmap = 0U;
    pending->lba       = internal_lba;
    pending->buffer    = buffer;
    ftl_pba_plane_invalidate(pending->new_pba);
    pending->cache_role = PEND_CACHE_ROLE_NONE;
    pend_validate(pending);

    *n_cw = n;

    pend_group_add_subop(ftl->dev->pending, gi);

    if (ftl_op_submit(cmd, FTL_OP_HOST_IO, NULL) != FTL_OK)
    {
        pend_remove(ftl->dev->pending, cmd_id);
        fc_command_release(cmd_id);
        pend_group_drop_subop(ftl->dev->pending, gi);
        return FTL_AGAIN;
    }

    return FTL_OK;
}

/**
 * @brief 写子操作：把窗口内 LBA 段交给 wbuf；不在这里建 NAND 命令。
 *
 * @param ftl 实例（data die）
 * @param gi 组下标
 * @param internal_lba 全局 host LBA
 * @param buffer 数据源
 * @param n_cw 入参兼出参（本轮最多可消费 / 实际消费的 LBA 数）
 * @return wb_handle 的三态：FTL_OK / FTL_AGAIN / FTL_ERROR
 *
 * @note 一个子操作不跨 pair 窗口；真正的 NAND 页编程由 wbuf 满页或序列收尾触发，
 *       本函数只负责把 LBA 段追加进写缓冲。
 */
static ftl_status_e host_write_subop_issue(ftl_ctx_s *ftl, WORD gi, DWORD internal_lba, void *buffer, BYTE *n_cw)
{
    BYTE n;
    {
        const DWORD window_end = ftl_lba_pair_base(internal_lba) + FTL_LBA_PER_PAIR;
        const BYTE  avail      = (window_end - internal_lba);

        n = (*n_cw < avail) ? *n_cw : avail;
    }

    // 回填窗口夹住后的实际消费数——调用者据此推进 g->next。
    *n_cw = n;

    wb_trigger_s trigger;
    memset(&trigger, 0, sizeof(trigger));
    trigger.kind = WBUF_TRIGGER_APPEND;
    trigger.lba  = internal_lba;
    trigger.data = buffer;
    trigger.n    = n;
    trigger.gi   = gi;

    return wb_handle(ftl->wbuf, &trigger, NULL);
}

/**
 * @brief drain 的瞬态背压是否有确定性完成源。
 *
 * @param dev 设备级 FTL 状态（pending / cache_stream / flags）
 * @param gi  被 drain 的组
 * @return true = 至少一项有确定完成时刻的进展；false = 结构性无进展
 *
 * @note 判据必须是**完成源**：L2P 加载 / 搬移 job / cache 序列 / Journal 页写或
 *       换块擦 / 待入账确认 / wbuf 编程。漏掉任何一项都会把正常等待误判成卡死。
 */
static BOOL host_drain_progress_pending(const ftl_dev_s *dev, WORD gi)
{
    const ftl_cache_seq_s *seq = &dev->cache_stream.seq;
    const pend_group_s    *g   = &dev->pending->groups[gi];

    const BOOL other_seq          = (seq->active == true) && (seq->owner_gi != gi);
    const BOOL write_ring_pending = (seq->kind == FTL_CACHE_SEQ_WRITE) && (seq->owner_gi == gi) &&
                                    ((seq->write.count > 0U) || (seq->write_inflight > 0U));
    const BOOL rd_inflight    = (seq->kind == FTL_CACHE_SEQ_READ) && (seq->owner_gi == gi) && (g->outstanding > 0U);
    const BOOL seq_closing    = (seq->closing == true) || (seq->close_requested == true) || (seq->break_requested == true) || (seq->draining == true);
    const BOOL seq_yield      = (seq->yield_pending == true);
    const BOOL confirm_parked = pend_find_op(dev->pending, PENDING_OP_WRITE_CONFIRM, NULL);
    const BOOL l2p_defer      = (dev->flags.l2p_defer == true);

    BOOL wb_busy  = false;
    BOOL jrn_busy = false;
    BOOL mig_busy = false;

    for (BYTE die = 0U; die < DIE_MAX; die++)
    {
        const ftl_ctx_s *f = ftl_ctx_get(die);

        wb_busy  = wb_busy || (wb_is_idle(f->wbuf) == false);
        jrn_busy = jrn_busy || (jrn_is_idle(f->journal) == false) || (jrn_has_erase_pending(f->journal) != false);
        mig_busy = mig_busy || (mig_is_busy(f->mig_handle) != false);
    }

    const BOOL progress = l2p_defer || mig_busy || other_seq || write_ring_pending || rd_inflight ||
                          seq_closing || seq_yield || jrn_busy || confirm_parked || wb_busy;

    return progress;
}

/**
 * @brief drain 终态卡死归因日志（限流）。
 *
 * @param ftl 诊断上下文（设备级状态 / 第一个 die 的池现场）
 * @param gi  被判定卡死的组
 */
static void host_group_note_stall(const ftl_ctx_s *ftl, WORD gi)
{
    const DWORD suppressed = s_nospace_log.suppressed;

    if (log_ratelimit_due(&s_nospace_log) == false)
    {
        return;
    }

    if (mig_gc_no_gain(ftl->mig_handle) != false)
    {
        LOGE(LOG_TAG_FTL "no space: GC no-gain (free=%hu) — IO_ERROR suppressed=%lu\r\n", ftl->alloc->free_count, suppressed);
    }

    LOGE(LOG_TAG_FTL "drain stalled gi=%hhu next=%lu/%lu suppressed=%lu\r\n", gi, ftl->dev->pending->groups[gi].next, ftl->dev->pending->groups[gi].total, suppressed);
    host_group_stall_dump(ftl, gi);
}

/**
 * @brief 读组泵：按 die-major 页序推进一个读组，直到完成 / 背压 / 失败。
 *
 * @param ftl 实例（设备级状态 + 调度器）
 * @param gi  pending 组下标
 *
 * @note 每个完整 pair 窗口先试 cache read 快路径，未命中再下发读子操作；
 *       跨 die 以 `DIE_MAX` 为步长。组终止（stall / 子操作失败）时必须关闭
 *       该组持有的 cache 序列门控，否则后续提交会被永久挡住。
 */
static void read_group_pump(ftl_ctx_s *ftl, WORD gi)
{
    pend_ctx_s   *table      = ftl->dev->pending;
    pend_group_s *g          = &table->groups[gi];
    const DWORD   start      = g->lba;
    const DWORD   end        = start + g->total;
    const DWORD   page_start = FTL_PAIR_PAGE_BEGIN(start);
    const DWORD   page_end   = FTL_PAIR_PAGE_END(end);

    // 组可能在本轮下发/完成过程中被释放，循环条件每轮重新读 g。
    while ((g->used == true) && (g->next < g->total) && (g->run_die < DIE_MAX))
    {
        ftl->dev->flags.l2p_defer = false;

        // 换到新 die：先定位它在窗口内的第一个 page（die-major 顺序）。
        if (g->run_valid == false)
        {
            const DWORD d = g->run_die;
            const DWORD p = FTL_DIE_FIRST_PAGE(page_start, d);

            if (p >= page_end)
            {
                g->run_die++;
                continue;
            }

            g->run_page  = p;
            g->run_lba   = FTL_PAIR_WINDOW_LBA(p, start);
            g->run_valid = true;
        }

        const DWORD page_lba     = FTL_PAIR_PAGE_BASE(g->run_page);
        const DWORD page_end_lba = FTL_PAIR_PAGE_END_LBA(g->run_page, end);

        // 组首/尾窗口可能不与 pair 对齐：把游标夹到本页基址。
        if (g->run_lba < page_lba)
        {
            g->run_lba = page_lba;
        }

        const DWORD remain = page_end_lba - g->run_lba;
        BYTE        n_cw   = FTL_PAIR_WINDOW_COUNT(remain);
        void       *buffer = FTL_PAIR_WINDOW_BUFFER(g->completion.buffer, g->run_lba, start);
        ftl_ctx_s  *sub    = ftl_ctx_get(g->run_die);

        // 只有「完整 pair + 窗口对齐」才值得进 cache read 批：批成员按 PBA 所在
        // die 分组，首个 LBA 已映射时用它的 PBA die 取批上下文。
        if ((g->run_lba == page_lba) && (remain >= FTL_LBA_PER_PAIR))
        {
            const DWORD pages_left = FTL_DIE_PAGES_LEFT(page_end, g->run_page);
            const DWORD step       = DIE_MAX * FTL_LBA_PER_PAIR;
            DWORD       used       = 0U;
            ftl_ctx_s  *cache_ftl  = sub;

            {
                DWORD p0;

                if ((l2p_read_owner(g->run_lba, &p0) == FTL_OK) && (pba_is_valid(p0) != false))
                {
                    cache_ftl = ftl_ctx_get(pba_to_die(p0));
                }
            }

            ftl_cache_io_req_s cache_req;

            cache_req.ftl      = cache_ftl;
            cache_req.gi       = gi;
            cache_req.lba      = g->run_lba;
            cache_req.buffer   = buffer;
            cache_req.remain   = pages_left * FTL_LBA_PER_PAIR;
            cache_req.lba_step = step;

            const ftl_cache_read_result_e cr = ftl_cache_read_try(&cache_req, &used);

            // 快路径一次消费多个完整 pair：直接跳到同 die 的下一页。
            if (cr == FTL_CACHE_READ_OK)
            {
                const DWORD pages_used = used / FTL_LBA_PER_PAIR;

                g->stalls = 0U;
                g->next += used;
                g->run_page += pages_used * DIE_MAX;
                if (g->run_page >= page_end)
                {
                    g->run_die++;
                    g->run_valid = false;
                }
                else
                {
                    g->run_lba = FTL_PAIR_PAGE_BASE(g->run_page);
                }
                continue;
            }
            // 连续背压且没有任何确定完成源，才判真卡死；否则保持组等待。
            if (cr == FTL_CACHE_READ_AGAIN)
            {
                if ((++g->stalls > FTL_DRAIN_STALL_MAX) && (host_drain_progress_pending(ftl->dev, gi) == false))
                {
                    host_group_note_stall(ftl, gi);
                    g->aggregate_status = SSD_STATUS_IO_ERROR;
                    g->next             = g->total;
                    ftl_cache_seq_close(ftl, gi);
                }
                break;
            }
            if (cr == FTL_CACHE_READ_ERROR)
            {
                g->aggregate_status = SSD_STATUS_IO_ERROR;
                g->next             = g->total;
                ftl_cache_seq_close(ftl, gi);
                break;
            }
        }

        // 子操作可同步完成并释放组；调用后必须重新取组指针。
        const ftl_status_e st = host_read_subop_issue(sub, gi, g->run_lba, buffer, &n_cw);

        g = &table->groups[gi];

        if (st == FTL_OK)
        {
            g->stalls = 0U;
            g->next += n_cw;
            g->run_lba += n_cw;

            // 本页窗口消费完：同 die 下一页；越过组尾则换 die。
            if (g->run_lba >= page_end_lba)
            {
                g->run_page = FTL_DIE_NEXT_PAGE(g->run_page);
                if (g->run_page >= page_end)
                {
                    g->run_die++;
                    g->run_valid = false;
                }
                else
                {
                    g->run_lba = FTL_PAIR_PAGE_BASE(g->run_page);
                }
            }
            continue;
        }

        if (st == FTL_AGAIN)
        {
            if ((++g->stalls > FTL_DRAIN_STALL_MAX) && (host_drain_progress_pending(ftl->dev, gi) == false))
            {
                host_group_note_stall(ftl, gi);
                g->aggregate_status = SSD_STATUS_IO_ERROR;
                g->next             = g->total;
                ftl_cache_seq_close(ftl, gi);
            }
            break;
        }

        LOGE_RL(&s_subop_fail_log, LOG_TAG_FTL "read subop failed gi=%hhu next=%lu/%lu", gi, g->next, g->total);
        g->aggregate_status = SSD_STATUS_IO_ERROR;
        g->next             = g->total;
        ftl_cache_seq_close(ftl, gi);
        break;
    }

    pend_group_maybe_finish(table, gi);
}

/**
 * @brief 写组泵：按 die-major 页序把一个写组追加进 wbuf，并推进 cache program。
 *
 * @param ftl 实例（设备级状态 + 调度器）
 * @param gi  pending 组下标
 *
 * @note 写路径只做 pair 窗口夹取 + wbuf APPEND；页编程、cache program 序列和
 *       写确认由后续服务推进。组终止时同样关闭该组持有的 cache 序列门控。
 */
static void write_group_pump(ftl_ctx_s *ftl, WORD gi)
{
    pend_ctx_s   *table      = ftl->dev->pending;
    pend_group_s *g          = &table->groups[gi];
    const DWORD   start      = g->lba;
    const DWORD   end        = start + g->total;
    const DWORD   page_start = FTL_PAIR_PAGE_BEGIN(start);
    const DWORD   page_end   = FTL_PAIR_PAGE_END(end);

    // 组可能在本轮下发/完成过程中被释放，循环条件每轮重新读 g。
    while ((g->used == true) && (g->next < g->total) && (g->run_die < DIE_MAX))
    {
        ftl->dev->flags.l2p_defer = false;

        // 换到新 die：先定位它在窗口内的第一个 page（die-major 顺序）。
        if (g->run_valid == false)
        {
            const DWORD d = g->run_die;
            const DWORD p = FTL_DIE_FIRST_PAGE(page_start, d);

            if (p >= page_end)
            {
                g->run_die++;
                continue;
            }

            g->run_page  = p;
            g->run_lba   = FTL_PAIR_WINDOW_LBA(p, start);
            g->run_valid = true;
        }

        const DWORD page_lba     = FTL_PAIR_PAGE_BASE(g->run_page);
        const DWORD page_end_lba = FTL_PAIR_PAGE_END_LBA(g->run_page, end);

        // 组首/尾窗口可能不与 pair 对齐：把游标夹到本页基址。
        if (g->run_lba < page_lba)
        {
            g->run_lba = page_lba;
        }

        const DWORD remain = page_end_lba - g->run_lba;
        BYTE        n_cw   = FTL_PAIR_WINDOW_COUNT(remain);
        void       *buffer = FTL_PAIR_WINDOW_BUFFER(g->completion.buffer, g->run_lba, start);
        ftl_ctx_s  *sub    = ftl_ctx_get(g->run_die);

        // 完整 pair 且按 die stride 连续时批量进 cache program；否则退回 wbuf
        // 的单窗口追加，避免在不满页时提前开序列。
        if ((g->run_lba == page_lba) && (remain >= FTL_LBA_PER_PAIR))
        {
            const DWORD pages_left = FTL_DIE_PAGES_LEFT(page_end, g->run_page);
            const DWORD step       = DIE_MAX * FTL_LBA_PER_PAIR;
            DWORD       used       = 0U;

            ftl_cache_io_req_s cache_req;

            cache_req.ftl      = sub;
            cache_req.gi       = gi;
            cache_req.lba      = g->run_lba;
            cache_req.buffer   = buffer;
            cache_req.remain   = pages_left * FTL_LBA_PER_PAIR;
            cache_req.lba_step = step;

            const ftl_cache_write_result_e cw = ftl_cache_write_try(&cache_req, &used);

            // 快路径一次消费多个完整 pair：直接跳到同 die 的下一页。
            if (cw == FTL_CACHE_WRITE_OK)
            {
                const DWORD pages_used = used / FTL_LBA_PER_PAIR;

                g->stalls = 0U;
                g->next += used;
                g->run_page += pages_used * DIE_MAX;
                if (g->run_page >= page_end)
                {
                    g->run_die++;
                    g->run_valid = false;
                }
                else
                {
                    g->run_lba = FTL_PAIR_PAGE_BASE(g->run_page);
                }
                continue;
            }
            // 连续背压且没有任何确定完成源，才判真卡死；否则保持组等待。
            if (cw == FTL_CACHE_WRITE_AGAIN)
            {
                if ((++g->stalls > FTL_DRAIN_STALL_MAX) && (host_drain_progress_pending(ftl->dev, gi) == false))
                {
                    host_group_note_stall(ftl, gi);
                    g->aggregate_status = SSD_STATUS_IO_ERROR;
                    g->next             = g->total;
                    ftl_cache_seq_close(ftl, gi);
                }
                break;
            }
            if (cw == FTL_CACHE_WRITE_ERROR)
            {
                g->aggregate_status = SSD_STATUS_IO_ERROR;
                g->next             = g->total;
                ftl_cache_seq_close(ftl, gi);
                break;
            }
        }

        // 子操作可同步完成并释放组；调用后必须重新取组指针。
        const ftl_status_e st = host_write_subop_issue(sub, gi, g->run_lba, buffer, &n_cw);

        g = &table->groups[gi];

        if (st == FTL_OK)
        {
            g->stalls = 0U;
            g->next += n_cw;
            g->run_lba += n_cw;

            // 本页窗口消费完：同 die 下一页；越过组尾则换 die。
            if (g->run_lba >= page_end_lba)
            {
                g->run_page = FTL_DIE_NEXT_PAGE(g->run_page);
                if (g->run_page >= page_end)
                {
                    g->run_die++;
                    g->run_valid = false;
                }
                else
                {
                    g->run_lba = FTL_PAIR_PAGE_BASE(g->run_page);
                }
            }
            continue;
        }

        if (st == FTL_AGAIN)
        {
            if ((++g->stalls > FTL_DRAIN_STALL_MAX) && (host_drain_progress_pending(ftl->dev, gi) == false))
            {
                host_group_note_stall(ftl, gi);
                g->aggregate_status = SSD_STATUS_IO_ERROR;
                g->next             = g->total;
                ftl_cache_seq_close(ftl, gi);
            }
            break;
        }

        LOGE_RL(&s_subop_fail_log, LOG_TAG_FTL "write subop failed gi=%hhu next=%lu/%lu", gi, g->next, g->total);
        g->aggregate_status = SSD_STATUS_IO_ERROR;
        g->next             = g->total;
        ftl_cache_seq_close(ftl, gi);
        break;
    }

    pend_group_maybe_finish(table, gi);
}

void ftl_host_group_drain(ftl_ctx_s *ftl, WORD gi)
{
    ASSERT(ftl != NULL);
    ASSERT(gi < FTL_GROUP_MAX);

    const pend_group_s *g = &ftl->dev->pending->groups[gi];

    if (g->used == false)
    {
        return;
    }

    if (g->op == PENDING_OP_READ)
    {
        read_group_pump(ftl, gi);
    }
    else
    {
        write_group_pump(ftl, gi);
    }
}

/* ── take ── */

/**
 * @brief 取走「延迟错误」标志（读-改-清）
 *
 * @param ftl 实例
 * @return true 有错误；false 无
 */
BOOL ftl_take_deferred_error(ftl_ctx_s *ftl)
{
    if (ftl == NULL)
    {
        return false;
    }

    const BOOL has = ftl->dev->flags.deferred_error;

    ftl->dev->flags.deferred_error = false;
    if (has != false)
    {
        STATS_INC(ftl->dev->stats.deferred_taken);
    }
    return has;
}

/* ── submit ── */

/**
 * @brief host 读提交：校验 + 建组 + 快路径下发。
 *
 * @param req host 读请求（count = 连续 LBA 数，buffer 非空）
 * @return FTL_OK 已建组；FTL_AGAIN 组槽 / scheduler 满；FTL_ERROR 参数非法 / 越界 / deferred error
 *
 * @note 读路径不查写 admission、不重置写流；读预取只在本组下发完后触发。
 */
ftl_status_e ftl_submit_read(const ftl_io_req_s *req)
{
    // host 入口不可信（H29）：NULL / 起点 LBA 越界必须先于 owner die 解析拒绝。
    if ((req == NULL) || (req->lba >= FTL_LBA_MAX))
    {
        return FTL_ERROR;
    }

    ftl_ctx_s *home = ftl_ctx_get(ftl_lba_region_owner_die(req->lba));

    if ((home == NULL) || (req->buffer == NULL))
    {
        return FTL_ERROR;
    }

    // VWC 的延后错误：上一次已回执的写失败，由下一条命令承载一次。
    if (home->dev->flags.deferred_error == true)
    {
        home->dev->flags.deferred_error = false;
        LOGE(LOG_TAG_FTL "read: deferred write error from an earlier acked segment — fail this command once\r\n");
        return FTL_ERROR;
    }

    const DWORD count = req->count;

    if (count == 0U)
    {
        return FTL_ERROR;
    }

    if (count > (FTL_LBA_MAX - req->lba))
    {
        LOGE(LOG_TAG_FTL "read lba out of range lba=%lu count=%lu\r\n", req->lba, count);
        return FTL_ERROR;
    }

    // 提交读会刷新读流并复位写流；方向切换由 cache 序列门控决定能否延续。
    host_stream_note(&home->dev->cache_stream.read, req->lba, count);
    host_stream_reset(&home->dev->cache_stream.write);

    ftl_sched_host_reap(home);

    BYTE gi = 0U;

    if (pend_group_alloc(home->dev->pending, &gi) == false)
    {
        LOGE(LOG_TAG_FTL "read: no free group slot\r\n");
        return FTL_AGAIN;
    }

    // 组字段必须在 begin / kick 之前填完整：下发路径会立刻读取游标与 buffer。
    pend_group_s *g      = &home->dev->pending->groups[gi];
    g->op                = PENDING_OP_READ;
    g->total             = count;
    g->next              = 0U;
    g->outstanding       = 0U;
    g->stalls            = 0U;
    g->run_die           = 0U;
    g->run_page          = 0U;
    g->run_lba           = 0U;
    g->run_valid         = false;
    g->lba               = req->lba;
    g->completion.buffer = req->buffer;
    g->aggregate_status  = SSD_STATUS_OK;
    g->cmd_remaining     = req->cmd_remaining;

    // begin 失败只回滚组槽；此时还没有子操作，也没有 cache 序列归属。
    if (ftl_sched_host_begin(home->sched, gi, true) == false)
    {
        pend_group_release(home->dev->pending, gi);
        return FTL_AGAIN;
    }

    // 设备级 cache 序列只允许一条：连续读才延续；读序列被打断就直接放弃，
    // 写序列被打断只能请求收尾（已提前回执的页不能 abort）。
    if (home->dev->cache_stream.seq.active == true)
    {
        const BOOL continues = (home->dev->cache_stream.seq.kind == FTL_CACHE_SEQ_READ) &&
                               (home->dev->cache_stream.seq.next_lba == req->lba);

        if (continues == false)
        {
            if (home->dev->cache_stream.seq.kind == FTL_CACHE_SEQ_READ)
            {
                ftl_cache_seq_release(home);
            }
            else
            {
                home->dev->cache_stream.seq.close_requested = true;
            }
        }
    }

    // 完成回调字段在 kick 前填好：快路径可能同步完成整个组。
    g->completion.complete_flag   = req->complete_flag;
    g->completion.status_out      = req->status_out;
    g->completion.on_complete     = req->on_complete;
    g->completion.on_complete_ctx = req->on_complete_ctx;
    g->completion.read_ready      = req->read_ready;
    g->completion.read_ready_ctx  = req->read_ready_ctx;

    host_seq_note_read(home, req);
    const DWORD seq_gen = home->dev->cache_stream.prefetch_generation;

    // kick 可能同步推进到组完成；预取判据必须看 kick 之后的状态。
    ftl_sched_host_kick(home, gi);

    const pend_group_s *g_done = &home->dev->pending->groups[gi];

    if (g_done->next >= g_done->total)
    {
        host_seq_prefetch_pending(home, seq_gen);
    }

    return FTL_OK;
}

/**
 * @brief host 写提交：校验 + admission + 建组 + 快路径下发。
 *
 * @param req host 写请求（count = 连续 LBA 数，buffer 非空）
 * @return FTL_OK 已建组；
 *         FTL_AGAIN 写 admission / 组槽 / scheduler 满；
 *         FTL_ERROR 参数非法 / 越界 / deferred error
 *
 * @note 写路径不碰读预取、read_ready；会重置顺序读流，并处理 cache 写序列延续。
 */
ftl_status_e ftl_submit_write(const ftl_io_req_s *req)
{
    if ((req == NULL) || (req->lba >= FTL_LBA_MAX))
    {
        return FTL_ERROR;
    }

    ftl_ctx_s *home = ftl_ctx_get(ftl_lba_region_owner_die(req->lba));

    if ((home == NULL) || (req->buffer == NULL))
    {
        return FTL_ERROR;
    }

    if (home->dev->flags.deferred_error == true)
    {
        home->dev->flags.deferred_error = false;
        LOGE(LOG_TAG_FTL "write: deferred write error from an earlier acked segment — fail this command once\r\n");
        return FTL_ERROR;
    }

    if (ftl_sched_host_write_is_admitted(home) == false)
    {
        return FTL_AGAIN;
    }

    const DWORD count = req->count;

    if (count == 0U)
    {
        return FTL_ERROR;
    }

    if (count > (FTL_LBA_MAX - req->lba))
    {
        LOGE(LOG_TAG_FTL "write lba out of range lba=%lu count=%lu\r\n", req->lba, count);
        return FTL_ERROR;
    }

    ftl_seq_reset(home);
    // 提交写会刷新写流并复位读流；写序列只能在连续 LBA 上延续。
    host_stream_note(&home->dev->cache_stream.write, req->lba, count);
    host_stream_reset(&home->dev->cache_stream.read);

    ftl_sched_host_reap(home);

    BYTE gi = 0U;

    if (pend_group_alloc(home->dev->pending, &gi) == false)
    {
        LOGE(LOG_TAG_FTL "write: no free group slot\r\n");
        return FTL_AGAIN;
    }

    // 组字段必须在 begin / kick 之前填完整：下发路径会立刻读取游标与 buffer。
    pend_group_s *g      = &home->dev->pending->groups[gi];
    g->op                = PENDING_OP_WRITE;
    g->total             = count;
    g->next              = 0U;
    g->outstanding       = 0U;
    g->stalls            = 0U;
    g->run_die           = 0U;
    g->run_page          = 0U;
    g->run_lba           = 0U;
    g->run_valid         = false;
    g->lba               = req->lba;
    g->completion.buffer = req->buffer;
    g->aggregate_status  = SSD_STATUS_OK;
    g->cmd_remaining     = req->cmd_remaining;

    // begin 失败只回滚组槽；此时还没有子操作，也没有 cache 序列归属。
    if (ftl_sched_host_begin(home->sched, gi, false) == false)
    {
        pend_group_release(home->dev->pending, gi);
        return FTL_AGAIN;
    }

    // 与读提交同一套门控：连续写延续写序列；方向切换时读序列直接放弃，
    // 写序列请求 padding 收尾（已提前回执的页必须走有序结束）。
    if (home->dev->cache_stream.seq.active == true)
    {
        const BOOL continues = (home->dev->cache_stream.seq.kind == FTL_CACHE_SEQ_WRITE) &&
                               (home->dev->cache_stream.seq.next_lba == req->lba);

        if (continues == false)
        {
            if (home->dev->cache_stream.seq.kind == FTL_CACHE_SEQ_READ)
            {
                ftl_cache_seq_release(home);
            }
            else
            {
                home->dev->cache_stream.seq.close_requested = true;
            }
        }
    }

    // 完成回调字段在 kick 前填好：快路径可能同步完成整个组。
    g->completion.complete_flag   = req->complete_flag;
    g->completion.status_out      = req->status_out;
    g->completion.on_complete     = req->on_complete;
    g->completion.on_complete_ctx = req->on_complete_ctx;
    g->completion.read_ready      = req->read_ready;
    g->completion.read_ready_ctx  = req->read_ready_ctx;

    // kick 只尝试立即下发；遇到背压由组泵后续重试，本函数仍按已建组返回。
    ftl_sched_host_kick(home, gi);

    return FTL_OK;
}

/* ── host_io ── */

/**
 * @brief 一个读 FC 命令的完成结算：回拷数据 / 失败分派，再结算所属组。
 *
 * @param ftl        实例
 * @param cmd        FC 命令（释放用）
 * @param pending    该命令对应的 pending 子操作
 * @param cmd_id     命令号（从 pending 表移除用）
 * @param completion FC 完成状态
 *
 * @note 普通读失败托管给 Read Recovery；cache read 成员失败不启动 RR——RR 会向
 *       同一 LUN 插命令，破坏 31h/3Fh cache 管线，因此直接报组错误。
 */
static void host_read_complete(ftl_ctx_s *ftl, fc_cmd_s *cmd, pend_req_s *pending, WORD cmd_id, const fc_cmd_status_s *completion)
{
    ssd_status_e sub_op_status = SSD_STATUS_OK;

    // 成功：按 desc 链序回拷；链比请求短时返回 IO_ERROR，不能把未写满的
    // 缓冲当数据交给 host。
    if (fc_cmd_status_is_success(completion->status))
    {
        sub_op_status = ftl_host_io_read_ok(ftl, cmd, pending, cmd_id);
#if SSD_STATS_PERSIST_ENABLE
        if (sub_op_status == SSD_STATUS_OK)
        {
            ftl_op_lifetime_note_host_io(ftl, pending, false);
        }
#endif
    }
    else if (pending->op == PENDING_OP_READ_CACHE)
    {
        // cache sequence 仍在同 LUN 队列里：这里启动 RR 会向同 LUN 插命令，
        // 破坏 31h/3Fh 管线。直接报组错误；后续成员照常完成。
        LOGE_RL(&s_cache_rd_err_log, LOG_TAG_FTL "cache read cmd failed lba=%lu cmd=%hu st=0x%02lX pba=%08lX", pending->lba, cmd_id, (DWORD)completion->status, ftl_cmd_pba(cmd));
        sub_op_status = SSD_STATUS_IO_ERROR;
    }
    else
    {
        // 普通读失败：子操作托管给 RR（保留 pending、组在飞数不递减），
        // 由恢复 job 收尾后再结算；不能在这里直接完成组。
        ftl_host_io_read_fail(ftl, pending);
        fc_command_release(cmd->cmd_id);
        return;
    }

    // 子操作完成 → 组聚合。owners 必须在 pend_remove 之前取走：组完成通知可能重入
    // ftl_submit_* 并复用本槽。
    const DWORD owners = pending->owners;

    pend_remove(ftl->dev->pending, cmd_id);
    pend_group_subop_finish_multi(ftl->dev->pending, owners, sub_op_status);
    fc_command_release(cmd->cmd_id);
}

/**
 * @brief 一个写 FC 命令的完成结算：page0 / cache 成员 / 普通写的确认与重试。
 *
 * @param ftl        实例
 * @param cmd        FC 命令（重试 / 释放用）
 * @param pending    该命令对应的 pending 子操作
 * @param cmd_id     命令号（从 pending 表移除用）
 * @param completion FC 完成状态
 *
 * @note cache program 成员由序列上下文结算，不走透明重试；普通写失败在限额内
 *       换新块重发一次，成功则组保持在飞，失败才按 IO_ERROR 收尾。
 */
static void host_write_complete(ftl_ctx_s *ftl, fc_cmd_s *cmd, pend_req_s *pending, WORD cmd_id, const fc_cmd_status_s *completion)
{
    ssd_status_e sub_op_status = SSD_STATUS_OK;

    // cache program 成员：中间页/末页/失败均由 batch 上下文结算；
    // 不走透明重试（op44 不能回读重发），也不走普通写失败分支（不按 plane 标坏）。
    if (pend_op_is_write_cache(pending->op))
    {
        ftl_cache_write_member_finish(ftl, pending, completion);
        fc_command_release(cmd->cmd_id);
        return;
    }

    if (fc_cmd_status_is_success(completion->status))
    {
        // page0 异步写屏障：只记**本命令实际覆盖的 plane**。
        if (pending->op == PENDING_OP_WRITE_PAGE0)
        {
            for (BYTE plane = 0U; plane < PLANE_NUM; plane++)
            {
                alc_super_open_note_page_programmed(ftl->alloc, FTL_TEMP_HOT, pending->new_pba[plane]);
            }
        }
        else
        {
            for (BYTE p = 0U; p < PLANE_NUM; p++)
            {
                if (bit_mask_any(pending->cw_bitmap, ftl_cw_plane_mask(p)))
                {
                    alc_super_open_note_page_programmed(ftl->alloc, FTL_TEMP_HOT, pending->new_pba[p]);
                }
            }
        }

        // 普通写成功：确认 Journal + L2P。true = region 未就绪已转「待入账」，
        // 子操作脱钩，由 ftl_confirm_service 推进，不能在此递减组在飞数。
        if (ftl_host_io_write_ok(ftl, pending))
        {
#if SSD_STATS_PERSIST_ENABLE
            ftl_op_lifetime_note_host_io(ftl, pending, true);
#endif
            fc_command_release(cmd->cmd_id);
            return;
        }
    }
    else
    {
        ftl_host_io_write_fail(ftl, pending, completion);

        // 透明重试：同一页在新块上重发一次。成功 ⇒ 组保持 pending（不递减在飞数），
        // 由新命令的完成继续推进；失败 ⇒ 走原 IO_ERROR 收尾。
        if ((pending->op != PENDING_OP_WRITE_PAGE0) && (pending->retry_count < FTL_WRITE_RETRY_MAX) &&
            (ftl_write_retry(ftl, pending, cmd) == FTL_OK))
        {
            fc_command_release(cmd->cmd_id);
            return;
        }

        sub_op_status = SSD_STATUS_IO_ERROR;
    }

    const DWORD owners = pending->owners;

    pend_remove(ftl->dev->pending, cmd_id);
    pend_group_subop_finish_multi(ftl->dev->pending, owners, sub_op_status);
    fc_command_release(cmd->cmd_id);
}

/**
 * @brief host IO 命令完成入口：只做方向分派与查找，具体结算在 read/write complete。
 *
 * @param ftl        实例
 * @param completion FC 完成状态
 * @param ctx        恒 NULL（本函数自己 pend_find）
 */
void ftl_host_io_op_callback(ftl_ctx_s *ftl, const fc_cmd_status_s *completion, void *ctx)
{
    SSD_DISCARD(ctx);

    WORD      cmd_id = completion->cmd_id;
    fc_cmd_s *cmd    = fc_command_lookup(cmd_id);

    ASSERT(ftl != NULL);

    pend_req_s *pending = pend_find(ftl->dev->pending, cmd_id);

    if (pending == NULL)
    {
        fc_command_release(cmd->cmd_id);
        return;
    }

    if (pend_op_is_read(pending->op))
    {
        host_read_complete(ftl, cmd, pending, cmd_id, completion);
    }
    else
    {
        host_write_complete(ftl, cmd, pending, cmd_id, completion);
    }
}

/**
 * @brief 初始化 host I/O 的日志限流对象（NOLOAD，显式复位）。
 */
void ftl_host_io_init(void)
{
    log_ratelimit_init(&s_cache_rd_err_log, LOG_RATE_INTERVAL_MS);
    log_ratelimit_init(&s_lost_log, LOG_RATE_SLOW_INTERVAL_MS);
    log_ratelimit_init(&s_nospace_log, LOG_RATE_SLOW_INTERVAL_MS);
    log_ratelimit_init(&s_subop_fail_log, LOG_RATE_SLOW_INTERVAL_MS);
}
