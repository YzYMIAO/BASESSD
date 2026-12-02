/*
 * read_recovery.c — 读恢复（CRC 重读一次 + 预测性退役 + 块退役）
 *
 * 职责：
 *   · 读失败判定与恢复 job：一次正常读；仅 CRC_ERROR 允许再读一次；其余直接失败并退役；
 *   · 预测性退役：ECC 趋势 / read disturb 驱动的扫描与块退役；
 *   · 块健康状态机（HEALTHY → WARNING → CRITICAL → DYING，单调升级）。
 *
 * 关键机制：
 *   · 本文件只做判定与记录；搬移动由 migrate.c 的搬移 job 执行；
 *   · 恢复异步：完成服务只托管 pending 子操作，job 在 service 里推进；
 *   · 层内接口形参由调用者保证；实例绑定由 ftl_contract_verify 在 boot 期证明。
 *
 * 与其他模块：
 *   · 上游：host_io（读失败托管）、migrate（预测扫描 / 退役）、ftl_service（rr_handle）；
 *   · 下游：pending（组结算）、ftl_op（提交）、bbt（标坏）、allocator（BST 计数）、l2p_cache。
 */

#include "read_recovery.h"

#include "assertion.h"
#include "bbt.h" /* bbt_mark_bad */
#include "bit_ops.h"
#include "fc_interface.h"
#include "ftl.h"              /* ftl_ctx_s（含 pending[] / cache / rr_page_scratch） */
#include "ftl_fc_interface.h" /* ftl_async_read_page / ftl_cmd_read_data */
#include "ftl_op.h"           /* ftl_op_submit / FTL_OP_READ_RECOVERY */
#include "log.h"
#include "onfi_1_0.h"
#include "ssd_types.h"
#include "timer.h"

#include <string.h>

/* 文件级变量 */
// 每实例恢复整页暂存：定义归本模块，普通 .bss → AXI。
// 异步读完成与随后的写之间隔着若干轮服务循环，必须常驻。
static BYTE s_page_scratch[FTL_DIE_MAX][FTL_READ_USER_SIZE];

/* ── 文件级静态数据 ── */

// 不可恢复读的限流日志：坏块上的 LBA 会被 host（文件系统元数据）反复读，
// 逐次 LOGE 会写满 UART 并拖慢校验。5 s 一行 + suppressed；已 BAD 的块不再重复标坏。
static DWORD s_rr_unrec_log_ms;

static DWORD s_rr_unrec_suppressed;

/* ── unrec ── */

/**
 * @brief 判断不可恢复读日志是否该输出：5 s 一行；时钟缺失时每 64 条一行。
 *
 * @return true  本次输出
 *         false 限流中，本次只累加抑制计数
 */
static BOOL rr_unrec_log_is_due(void)
{
    return log_rate_due(&s_rr_unrec_log_ms, &s_rr_unrec_suppressed, LOG_RATE_SLOW_INTERVAL_MS);
}

/* ── desc ── */

/* 完成服务（ftl_read_recovery_op_callback 按 rr->stage 分派）
 *
 * 共同约定：命令的 release 与 rr_job_step 续跑**不**在这里做（见 dispatcher）——
 * 但 READ 分支必须在此把数据拷进 rr_page_scratch，因为 release 之后 desc 链失效。
 *
 * 读重试策略（SLC、本器件无 read-retry table）：
 *   · 无错误 ⇒ 成功；
 *   · **只有 CRC_ERROR** ⇒ 允许**一次**重读（总线/瞬态；CRC 能区分出来）；
 *   · UNC / NAND_FAIL / TIMEOUT / META_ERROR ⇒ 不重试，直接按失败结算。
 *     `0x89` 读电压重试在本器件是保留地址（空操作），邻居页辅助也无法恢复目标页，
 *     二者都**不实现**，失败即判坏。
 */
/**
 * @brief 扫 desc 链判断失败是否**只有 CRC**（RR 允许再读一次的唯一情形）。
 *
 * @param cmd 读命令（desc 链在 release 前有效）。
 *
 * @return true = 至少一个失败 CW，且所有失败 CW 的错误位都只有 CRC_ERROR。
 *
 * @note 命令级 DATA_ERROR 把 UNC/CRC/RAID 合并成一位；要判 CRC-only 必须回看 desc。
 */
static BOOL rr_desc_failure_is_crc_only(const fc_cmd_s *cmd)
{
    BOOL any = false;
    WORD did = cmd->desc_id;

    while (did != FC_DESC_ID_INVALID)
    {
        const fc_desc_s *d = fc_descriptor_lookup(did);

        if (d == NULL)
        {
            break;
        }

        const DWORD err = d->status & FC_CW_STATUS_ERROR_MASK;

        if (err != 0U)
        {
            if ((err & ~FC_CW_STATUS_CRC_ERROR) != 0U)
            {
                return false;
            }
            any = true;
        }
        did = d->next_id;
    }

    return any;
}

/* ── workspace ── */

/**
 * @brief 取本实例的恢复整页暂存（定义在 read_recovery.c；普通 .bss → AXI）
 *
 * @param die 紧凑 die 号（< FTL_DIE_MAX）
 * @return FTL_READ_USER_SIZE 字节的暂存区（非空）
 */
BYTE *rr_workspace_get(BYTE die)
{
    ASSERT(die < FTL_DIE_MAX);
    return s_page_scratch[die];
}

/* ── record ── */

/**
 * @brief 记录一次 ECC 位数，更新趋势（只升不降）
 *
 * 每次 read 完成后记录 ecc_bits，与上一次读数比较：连续上升则累加 rising_count，
 * 否则清零。三级水位（连续上升次数 / 单次高水位 / 单次上限）只升级 health，不回落；
 * 搬移由巡检与迁移 job 另行触发。恢复由 rr_retire_block 复位。
 *
 * @param track    ECC 趋势
 * @param ecc_bits 本次 ECC bit 数
 */
void rr_record_ecc(rr_ecc_track_s *track, BYTE ecc_bits)
{
    // 层内接口：调用者一律传 &bst_block_s.rr（BST 常驻，恒非 NULL）

    // 趋势：与上一次读数比较（last_ecc 即上次值），连续上升计数
    if (ecc_bits > track->last_ecc)
    {
        track->rising_count++;
    }
    else
    {
        track->rising_count = 0U; /* 不上升就清空连续计数 */
    }
    track->last_ecc = ecc_bits;

    // 健康状态**单调升级**：只取 max，绝不回落。
    // ⚠ 逐条直接赋值会让 CRITICAL/DYING 块在后续几次低 ECC 连续上升时被打回
    // WARNING（例如 1→2→3→4 触发 rising 门）——那会掩盖预测性退役信号。
    rr_block_health_e level = track->health;

    if ((track->rising_count >= RR_ECC_RISING_THRESHOLD) && (level < RR_BLOCK_WARNING))
    {
        level = RR_BLOCK_WARNING;
    }
    if ((ecc_bits >= RR_ECC_HIGH_WATER) && (level < RR_BLOCK_CRITICAL))
    {
        level = RR_BLOCK_CRITICAL;
    }
    if ((ecc_bits >= RR_ECC_MAX) && (level < RR_BLOCK_DYING))
    {
        level = RR_BLOCK_DYING;
    }
    track->health = level;
}

/**
 * @brief 记录一次块级读的 ECC 位数并累加 read_count
 *
 * 越界块号属内部簿记错误 ⇒ 断言。
 *
 * @param alloc    分配器
 * @param gblock   全局块号
 * @param ecc_bits 本次 ECC bit 数
 */
void rr_record_block_ecc(alc_s *alloc, WORD gblock, BYTE ecc_bits)
{
    // 前置条件：唯一调用者 migrate.c 传实例 alloc 与 ftl_gblock() 算出的块号；
    // gblock 的界内由 BST 唯一索引入口保证，此处只保留越界断言（H31）。
    ASSERT(gblock < FTL_BLOCK_TOTAL);

    bst_block_s *blk = &alloc->blocks[gblock];

    rr_record_ecc(&blk->rr, ecc_bits);
    blk->read_count++;
}

/* ── read ── */

/* 恢复 job（异步状态机）
 *
 * 三级管线的**分步**实现：rr_job_step 的 stage 序列每步只提交一条命令就返回。
 *
 *   读一次；**只有 CRC_ERROR** 允许再读一次；UNC/NAND/META 等直接失败。
 *   本器件 `0x89` 是保留地址（无读电压重试表），邻居页辅助也无法恢复目标页
 *   ⇒ 两者都**不实现**，失败即判坏。
 *   本 plane 失败 ⇒ 各 CW 清零 + bbt_mark_bad（XOR/RAID 恢复属后续阶段，不做）。
 *
 * ⚠ 本文件的每一条命令都走 ftl_async_* + ftl_op_submit（**不同步等待**）——
 *   服务函数里再跑完成泵就是嵌套泵（见 ftl_op.h）。
 * ⚠ rr_select_plane 里的 l2p_read 不同步加载：region 未命中时
 *   它起异步加载并返回 FTL_AGAIN，rr_job_step 原地等下轮（`stall_ms` 清零，
 *   加载在飞不算提交卡死）。本文件至此**零同步等待**。
 */

/**
 * @brief 提交一条页读（READ_RECOVERY 归属）；数据在完成时由 rr_read_handle_callback 拷进
 *        rr->page_scratch——**读**不像写那样在 prepare 阶段搬数据
 *        （见 ftl_async_read_page 的注释）。
 *
 * @param rr  实例（提交成功后 waiting = true，stall_ms 清零）
 * @param pba 目标页基址
 * @param cfg 页配置（CRC / random / ldpc / lba）
 *
 * @return FTL_OK    已建链并提交
 *         FTL_AGAIN 命令池空，或完成表 / SQ 满（命令已 release，可下轮重试）
 *         FTL_ERROR 入参、地址或建链失败
 */
static ftl_status_e rr_read_submit(rr_handle_s *rr, DWORD pba, const ftl_page_cfg_s *cfg)
{
    fc_cmd_s *cmd;

    const ftl_status_e st = ftl_async_read_page(&cmd, pba, cfg);
    if (st != FTL_OK)
    {
        return st;
    }

    rr->waiting = true;

    if (ftl_op_submit(cmd, FTL_OP_READ_RECOVERY, rr) != FTL_OK)
    {
        rr->waiting = false;
        fc_command_release(cmd->cmd_id);
        return FTL_AGAIN;
    }

    // ⚠ 卡死计数在**提交成功之后**才清零（不是准备成功时）：`ftl_op_submit` 自身失败
    // （完成表满 / SQ 满）也是一轮"提交不出去"，若在此前清零则计数永远停在 1、
    // submit deadline 永不触发。
    timer_deadline_clear(&rr->submit_deadline);

    return FTL_OK;
}

/**
 * @brief 处理 RR 页读完成：成功时拷数据，CRC 错误允许一次重读，其余进入结算。
 *
 * @param rr         实例（推进 stage / retry_count / last_status）
 * @param cmd        已完成命令（数据在 release 前从 desc 链拷出）
 * @param completion 完成状态（status 的 FC_CMD_STATUS_* 位）
 *
 * @note 拷数据必须早于 release（desc 链之后失效）；只有 CRC_ERROR 允许再读一次，
 *       UNC / NAND_FAIL / TIMEOUT / META_ERROR 直接交 rr_settle_plane 清零 + 标坏。
 */
static void rr_read_handle_callback(rr_handle_s *rr, fc_cmd_s *cmd, const fc_cmd_status_s *completion)
{
    rr->retry_count = rr->attempt;
    rr->last_status = completion->status; /* 收尾日志解码用 */

    if (fc_cmd_status_is_success(completion->status))
    {
        SSD_DISCARD(ftl_cmd_read_data(cmd, rr->page_scratch, FTL_READ_USER_SIZE));
        rr->recovered = true;
        rr->stage     = RR_STAGE_PLANE_END;
        return;
    }

    // 命令级 DATA_ERROR 合并了 UNC/CRC/RAID，CRC-only 要回看 desc；
    // NAND/FAILC/TIMEOUT/META 任意一个出现都不是 CRC-only。
    const DWORD err_bits = completion->status & FC_CMD_STATUS_ERROR_MASK;
    const BOOL  crc_only = (err_bits == FC_CMD_STATUS_DATA_ERROR) && rr_desc_failure_is_crc_only(cmd);

    if (crc_only && (rr->attempt < 2U))
    {
        rr->attempt++;
        rr->stage = RR_STAGE_READ; /* CRC 错：再读一次 */
    }
    else
    {
        rr->stage = RR_STAGE_PLANE_END; /* 数据不可恢复：交给结算（清零 + 标坏） */
    }
}

/* ── select ── */

/**
 * @brief 为当前 plane 找恢复目标页——该 plane 第一个被本子操作覆盖的 LBA 的映射。
 *
 * @param rr 实例。
 *
 * @return RR_PLANE_READY 找到（page / page_lba / first 已填）
 *         RR_PLANE_SKIP  本子操作不覆盖本 plane（或该 LBA 未映射）⇒ 调用者跳过本 plane
 *         RR_PLANE_WAIT  该 LBA 的 region **尚未就绪**（本函数已起异步加载）⇒ 调用者原地等待、下轮重来
 *
 * @note 选页循环只看**第一个** plane 匹配的 k（命中即 break，无论映射是否有效）。
 * 目标页取自 L2P 而非失败命令的 desc 链：读失败不改 L2P，二者同一。
 * ⚠ 三态：必须把"还不知道"（RR_PLANE_WAIT）与"未映射"（RR_PLANE_SKIP）分清——把前者当后者会让
 * RR 直接判"本 plane 无需恢复"，host 读到的是零填而非真数据。函数可重入（每轮从
 * 头扫，先清 page/page_lba/first）。
 */
static rr_plane_step_e rr_select_plane(rr_handle_s *rr)
{
    rr->page     = NAND_PBA_INVALID;
    rr->page_lba = 0U;
    rr->first    = 0U;

    for (BYTE k = 0U; k < rr->owner.n_cw; k++)
    {
        const DWORD l = (rr->owner.lba + k);

        if (ftl_lba_plane(l) == rr->plane)
        {
            DWORD cur;

            if (l2p_read(rr->cache, l, &cur) == FTL_AGAIN)
            {
                return RR_PLANE_WAIT; /* region 在加载：下轮再来 */
            }

            if (cur != NAND_PBA_INVALID)
            {
                rr->page     = pba_page(cur);
                rr->page_lba = ftl_lba_page(l);
                rr->first    = k;
            }
            break;
        }
    }

    return (rr->page != NAND_PBA_INVALID) ? RR_PLANE_READY : RR_PLANE_SKIP;
}

/* ── settle ── */

/**
 * @brief 结算当前 plane——恢复成功按 CW 偏移拷回 caller 缓冲，失败则清零 + 标坏块。
 *
 * @param rr 实例。
 *
 * @note 恢复读是**整页**读、从 CW0 起连续拷出（落 rr_page_scratch），而子操作
 * 可能只覆盖页内部分 CW ⇒ 必须按各 CW 的真实偏移（ftl_lba_cw）搬回，
 * 否则整段错位。
 */
static void rr_settle_plane(rr_handle_s *rr)
{
    for (BYTE k = 0U; k < rr->owner.n_cw; k++)
    {
        const DWORD l = (rr->owner.lba + k);

        if (ftl_lba_plane(l) != rr->plane)
        {
            continue;
        }
        BYTE *dst = rr->owner.upper_buf + (k * FTL_IU_BYTES);

        if (rr->recovered)
        {
            memcpy(dst, rr->page_scratch + (ftl_lba_cw(l) * FTL_IU_BYTES), FTL_IU_BYTES);
        }
        else
        {
            memset(dst, 0, FTL_IU_BYTES);
        }
    }

    if (rr->recovered == false)
    {
        rr->all_ok = false; /* 任一 plane 失败 ⇒ 整个托管子操作按 IO_ERROR 结算 */
        rr->planes_failed++;

        const DWORD lba      = rr->owner.lba + rr->first;
        const DWORD fail_pba = rr->page; /* 目标页基址（cw=0） */
        const DWORD fail_paa = pba_to_paa(fail_pba);
        const WORD  gblock   = ftl_pba_gblock(fail_pba);

        bst_block_s *const blk         = &rr->alloc->blocks[gblock];
        const BOOL         already_bad = ftl_block_is_bad(blk);

        // 读（含 CRC 重读）失败 ⇒ 页面已损坏提升为块级不可靠。
        // XOR/RAID 恢复未实现（CONFIG_FC_RAID=0）⇒ 块退役。
        // 已 BAD 的块不再重复 bbt_mark_bad（幂等但会重复记账/日志）：
        // · 已退役块被 host 反复重读是**预期降级**（数据已丢）⇒ 每 gblock 只打一次，
        // 其余只计数；
        // · 好块首次不可纠 ⇒ 完整现场（PBA/PAA/plane/block/page/cw + 解码状态）⇒ 限流。
        char stbuf[48];

        SSD_DISCARD(fc_cmd_status_str(rr->last_status, stbuf, sizeof(stbuf)));

        if (already_bad)
        {
            rr->already_bad_reads++;

            const DWORD word = (DWORD)gblock / 32U;
            const DWORD bit  = BIT(gblock % 32U);

            if ((rr->already_bad_logged[word] & bit) == 0U)
            {
                rr->already_bad_logged[word] |= bit;
                LOGW(LOG_TAG_RR "retired lba=%lu g=%hu st=%s (data lost, count=%lu)\r\n", lba, gblock, stbuf, rr->already_bad_reads);
            }
        }
        else
        {
            LOGE_RATE(rr_unrec_log_is_due(), s_rr_unrec_suppressed, LOG_TAG_RR "unc lba=%lu pba=0x%08lx paa=0x%08lx g=%hu pl=%hhu bk=%hu pg=%hhu cw=%hhu retry=%hhu st=%s", lba, fail_pba, fail_paa, gblock, pba_to_plane(fail_pba), pba_to_block(fail_pba), pba_to_page(fail_pba), pba_to_cw(fail_pba), rr->retry_count, stbuf);

            // 首次不可纠：dump 与失败 PBA/LBA 相关的最近写轨迹（判二次编程/写后读坏）。
            alc_trace_dump(rr->alloc, lba, fail_pba);

            SSD_DISCARD(bbt_mark_bad(rr->alloc, gblock));
        }
    }
    else
    {
        rr->planes_recovered++;
    }
}

/* ── job ── */

/**
 * @brief 收尾：释放被托管的 pending 槽 + 让 host 读组结算。
 *
 * @param rr 实例（释放后复位 stage / waiting / has_owner）
 *
 * @note owners 必须在释放**之前**取走——组完成通知可能重入并复用本槽。
 */
static void rr_job_finish(rr_handle_s *rr)
{
    const ssd_status_e status = (rr->all_ok) ? SSD_STATUS_OK : SSD_STATUS_IO_ERROR;

    // all_ok 是**所有被覆盖 plane 的聚合**：任一 plane 不可恢复或提交侧 abort
    // 都按 IO_ERROR 结算；全部恢复成功才报 OK（数据已由 rr_settle_plane 拷回）。
    // owners 已保存在 rr->owner（槽释放不影响本副本）；先释放槽再结算组。
    // 不新增逐次 done 行：读失败现场由 [RR  ] unc（限流）承担，恢复过程由
    // [RR  ] job 心跳（卡住时才出现）承担。每次恢复都打 done 在坏介质下会刷屏。

    pend_release_index(rr->pending, rr->owner.pending_idx);
    pend_group_subop_finish_multi(rr->pending, rr->owner.owners, status);

    rr->has_owner = false;
    rr->stage     = RR_STAGE_IDLE;
    rr->waiting   = false;
}

/**
 * @brief 卡死兜底：提交侧长期无进展（命令池泄漏），按恢复失败收尾。
 *
 * @param rr 实例（清零 caller 缓冲、聚合结果置失败，转 FINISH）
 *
 * @note **不**标坏块——卡死是控制器侧资源问题，与介质无关，标坏会白丢一个好块。
 */
static void rr_job_abort(rr_handle_s *rr)
{
    LOGE(LOG_TAG_RR "submit stalled, abort lba=%lu\r\n", rr->owner.lba);

    for (BYTE k = 0U; k < rr->owner.n_cw; k++)
    {
        memset(rr->owner.upper_buf + (k * FTL_IU_BYTES), 0, FTL_IU_BYTES);
    }

    rr->all_ok = false;
    rr->stage  = RR_STAGE_FINISH;
}

/**
 * @brief 推进状态机——跑纯计算 stage 直到提交出一条命令、或整个 job 收尾。
 *
 * @param rr 实例。
 *
 * @note **只在没有命令在飞时调用**（waiting == 0）。提交 stage 提交成功即
 * return（stage 原地不动，等完成服务函数改写）；提交失败（背压）同样
 * return，stage 不变 ⇒ 下轮 rr_handle 再试同一 stage（幂等）。
 */
static void rr_job_step(rr_handle_s *rr)
{
    for (;;)
    {
        switch (rr->stage)
        {
            case RR_STAGE_IDLE:
            {
                // 优先用 rr_trigger 登记的 owner；否则向 pending owner API 领取一个
                // 被托管的读子操作。都没有就空闲退出。
                if (rr->has_owner == false)
                {
                    pend_op_view_s view;

                    if (pend_op_view_get(rr->pending, PENDING_OP_READ_RECOVERY, &view) == false)
                    {
                        return;
                    }

                    rr->owner.owners      = view.owners;
                    rr->owner.pending_idx = view.index;
                    rr->owner.upper_buf   = (BYTE *)view.buffer;
                    rr->owner.lba         = view.lba;
                    rr->owner.n_cw        = view.n_cw;
                    rr->has_owner         = true;
                }

                rr->plane            = 0U;
                rr->recovered        = false;
                rr->planes_recovered = 0U;
                rr->planes_failed    = 0U;
                rr->all_ok           = true;                /* 聚合结果：任一 plane 失败才清零 */
                timer_deadline_clear(&rr->submit_deadline); /* 新 job：卡死计时从头算 */
                log_heartbeat_begin(&rr->hb);
                rr->stage = RR_STAGE_PLANE;
                break;
            }

            case RR_STAGE_PLANE:
            {
                rr_plane_step_e sel;

                if (rr->plane >= PLANE_NUM)
                {
                    rr->stage = RR_STAGE_FINISH;
                    break;
                }

                sel = rr_select_plane(rr);

                if (sel == RR_PLANE_WAIT)
                {
                    // L2P region 在加载：原地等，**不计**提交卡死——
                    // 加载在飞是有确定完成时刻的进展。rr_handle 每轮会 +1，这里清零。
                    timer_deadline_clear(&rr->submit_deadline);
                    return;
                }
                if (sel == RR_PLANE_SKIP)
                {
                    rr->plane++; /* 本子操作不覆盖本 plane ⇒ 跳过 */
                    break;
                }

                // 目标页所在块已是 BAD：重试/邻居只能白读 NAND。直接按失败结算
                // ——数据已不可恢复，早失败早返回（否则每次 host 读要白跑 8 次重试，
                // 校验速度被拖到写速度以下）。
                const WORD gblock = ftl_pba_gblock(rr->page);

                if (ftl_block_is_bad(&rr->alloc->blocks[gblock]))
                {
                    rr->stage = RR_STAGE_PLANE_END;
                    break;
                }

                rr->attempt     = 1U;
                rr->recovered   = false;
                rr->retry_count = 0U;
                rr->stage       = RR_STAGE_READ;
                break;
            }

            case RR_STAGE_READ:
            {
                const ftl_page_cfg_s *cfg = FTL_PAGE_CFG_DATA(rr->page_lba);
                const ftl_status_e    st  = rr_read_submit(rr, rr->page, cfg);

                // FTL_ERROR = 地址/建链硬失败 ⇒ 立即 abort；FTL_AGAIN = 背压 ⇒
                // stage 不变，下轮 rr_handle 重试。
                if (st == FTL_ERROR)
                {
                    rr_job_abort(rr);
                }
                return;
            }

            case RR_STAGE_PLANE_END:
                rr_settle_plane(rr);
                rr->plane++;
                rr->stage = RR_STAGE_PLANE;
                break;

            case RR_STAGE_FINISH:
                rr_job_finish(rr);
                break; /* 回到 IDLE，继续看还有没有下一个托管项 */

            default:
                ASSERT(0); /* 状态机无此态 */
                return;
        }
    }
}

/* ── get ── */

/**
 * @brief 取 ECC 趋势的健康档位
 *
 * NULL 按健康处理（调用方没有 ECC 追踪时）。
 *
 * @param track ECC 趋势（可 NULL）
 * @return 健康档位
 */
rr_block_health_e rr_get_health(const rr_ecc_track_s *track)
{
    if (track == NULL)
    {
        return RR_BLOCK_HEALTHY;
    }

    return track->health;
}

/* ── predictive ── */

/**
 * @brief 扫描 BST 找预测性退役候选
 *
 * 只扫 CLOSED（跳过 OPEN/FREE/BAD/LOG/RETIRED），返回全局物理 Block 号。
 * 命中 Open SB 的块不搬（还在写），等关闭后再巡检。
 * 预测性退役第一信号；调用者 mig_predict_begin 用 sb_id 反查 Closed 条目。
 *
 * @param alloc  分配器
 * @param gblock 输出：命中的全局块号
 * @return true 命中；false 无候选
 */
BOOL rr_predictive_scan(const alc_s *alloc, WORD *gblock)
{
    // 层内接口：唯一调用者 mig_predict_begin 传 rr->alloc 与局部 gblock

    for (WORD i = 0U; i < FTL_BLOCK_TOTAL; i++)
    {
        const bst_block_s *b = &alloc->blocks[i];

        // 预测性退役只针对 Closed 块：Open 还在写、Free 没数据、Retired/Bad 已出局
        if (ftl_block_state(b) != FTL_BLOCK_STATE_CLOSED)
        {
            continue;
        }

        // ECC 趋势（连续上升 ≥RISING / 单次 ≥HIGH_WATER）或 read disturb
        // 高水位（read_count 超阈值，预测性退役第一信号）都触发搬移。
        if ((b->rr.health >= RR_BLOCK_CRITICAL) || (b->read_count >= RR_READ_DISTURB_THRESHOLD))
        {
            // 候选 SB 的另一个 plane 若已 BAD，migrate 读它必失败并 abort，
            // 而巡检每轮仍返回同一块 ⇒ 预测路径永久卡死。跳过该 SB。
            const WORD sb_id = ftl_block_sb_id(b);

            if (sb_id >= alloc->closed_sb_count)
            {
                continue; /* 状态与闭链表不一致（不应发生）：不拿它冒险 */
            }

            const super_block_s *sb       = alc_super_closed_get_at(alloc, sb_id);
            BOOL                 bad_peer = false;

            for (BYTE p = 0U; p < PLANE_NUM; p++)
            {
                if (super_block_has_plane(sb, p) == false)
                {
                    continue;
                }
                const WORD peer_gblock = ftl_gblock(p, sb->plane_blocks[p]);

                if (ftl_block_is_bad(&alloc->blocks[peer_gblock]))
                {
                    bad_peer = true;
                    break;
                }
            }
            if (bad_peer)
            {
                continue;
            }

            *gblock = i;
            return true;
        }
    }

    return false;
}

/* ── retire ── */

/**
 * @brief 把块置为 RETIRED（不标坏、仍可读）
 *
 * 有效数据已由调用方搬走，本函数：
 *   - 置 RETIRED（互斥枚举 ⇒ 一行赋值即抹掉原状态；温度字段正交，不动）
 *   - 清反向索引 sb_id → NO_SB
 *   - 复位 rr 健康（health=HEALTHY、rising_count=0、last_ecc=0、read_count=0）
 *     块仍可读（ECC 能纠），只是不再当新块分配。
 *
 * 计数随下一次 Checkpoint 的磨损快照持久化（无独立 dirty 标记）。
 *
 * @param b 块条目
 */
void rr_retire_block(bst_block_s *b)
{
    // 层内接口：唯一调用者 ftl_migrate_op_callback（MIG_ERASE 完成分支）传 rr->alloc.blocks[gblock]

    // 退役：不再分配新数据（RETIRED 态），不标坏（BBT 不删、仍可读）。
    // ⚠ **调用者负责先把该块驱逐出 Free Pool**（本函数只拿 bst_block_s*，拿不到 gblock）——
    // 只置 RETIRED 挡不住分配：alc_free_find_block 的判据是
    // Free Pool **数组**（只跳过 is_bad），留在池里的退役块照样会被选中。
    // 由 migrate.c 的 MIG_ERASE RETIRE 分支调 alc_free_remove 完成。
    ftl_block_set_state(b, FTL_BLOCK_STATE_RETIRED);
    ftl_block_set_sb(b, FTL_BLOCK_NO_SB);

    // 健康复位：块仍活着，ECC 趋势重计（read_count 归零，read disturb 重计）
    b->rr.health       = RR_BLOCK_HEALTHY;
    b->rr.rising_count = 0U;
    b->rr.last_ecc     = 0U;
    b->read_count      = 0U;
}

/**
 * @brief 按 gblock 退役块
 *
 * 置 RETIRED（不标坏、仍可读）；调用者负责先把块驱逐出 Free Pool。
 *
 * @param alloc  分配器
 * @param gblock 全局块号
 */
void rr_retire_block_at(alc_s *alloc, WORD gblock)
{
    // 前置条件：唯一调用者 migrate.c 传实例 alloc 与 ftl_gblock() 算出的块号。
    ASSERT(gblock < FTL_BLOCK_TOTAL);

    rr_retire_block(&alloc->blocks[gblock]);
}

/* ── init ── */

/**
 * @brief 装配 RR handle：清零、绑定 cache/alloc/scratch/pending
 *
 * 不碰介质。
 *
 * @param rr           handle
 * @param cache        L2P cache
 * @param alloc        分配器
 * @param page_scratch 整页暂存
 * @param pending      pending 表
 */
void rr_init(rr_handle_s *rr, l2p_cache_s *cache, alc_s *alloc, BYTE *page_scratch, pend_ctx_s *pending)
{
    // 前置条件：ftl_init 调本函数前已由 contract_check_handles 证明各容器非空
    // （cache / alloc / rr_page_scratch / pending 均为实例内嵌对象的地址）⇒ 不重复检查。
    memset(rr, 0, sizeof(*rr));
    rr->cache        = cache;
    rr->alloc        = alloc;
    rr->topo         = alc_topo(alloc);
    rr->page_scratch = page_scratch;
    rr->pending      = pending;
}

/* ── trigger ── */

/**
 * @brief 登记一个待恢复 owner
 *
 * 单飞行：空闲时才接受；忙时丢弃（托管项仍在 pending 表，job 结束后再领）。
 *
 * @param rr    handle
 * @param owner 托管子操作
 */
void rr_trigger(rr_handle_s *rr, const rr_owner_s *owner)
{
    // 单飞行：busy 时不覆盖当前 owner；被托管的 pending 项仍在表里，
    // 当前 job 结束后由 pending 端口的 take 领走。
    if ((rr->stage == RR_STAGE_IDLE) && (rr->has_owner == false))
    {
        rr->owner     = *owner;
        rr->has_owner = true;
    }
}

/* ── handle ── */

/**
 * @brief RR job 每轮入口
 *
 * 空闲清心跳；在飞打心跳并推进 stage；无在飞时领取托管项或判提交超时。
 *
 * @param rr handle
 */
void rr_handle(rr_handle_s *rr)
{
    // 心跳（见 log.h / timer.h）：只在 age >= 5 s 时打一行 stage/age（正常恢复不刷）。
    // ⚠ 判「在飞」用 stage 而非 waiting——提交侧背压时 stage 不变但无命令在飞，
    // 那段同样属于「job 卡住」，正是心跳要暴露的。
    if (rr->stage == RR_STAGE_IDLE)
    {
        log_heartbeat_end(&rr->hb);
    }
    else if ((log_heartbeat_age_ms(&rr->hb) >= LOG_RATE_SLOW_AFTER_MS) && log_heartbeat_due(&rr->hb))
    {
        LOGI(LOG_TAG_RR "job stage=%d plane=%hhu attempt=%hhu retry=%hhu age=%lums\r\n", rr->stage, rr->plane, rr->attempt, rr->retry_count, log_heartbeat_age_ms(&rr->hb));
    }

    if (rr->waiting == false)
    {
        if (rr->stage == RR_STAGE_IDLE)
        {
            rr_job_step(rr); /* 无 job：看有没有新托管的子操作 */
        }
        else
        {
            // 有 job 却没在飞 = 上轮提交失败。连续无进展超过 submit deadline ⇒ 判卡死收尾。
            const DWORD now_ms = platform_now_ms();

            if (now_ms != 0U)
            {
                // 只有序列**仍在推进**时，门控拒绝才是预期等待（下一窗口会收尾）。
                // 序列只剩被托管的恢复项时不算进展：deadline 必须计时，否则恢复读
                // 被结构性挡住时 host 读会无限挂起。
                if (ftl_op_cache_seq_is_progressing() == true)
                {
                    timer_deadline_clear(&rr->submit_deadline);
                }
                else if (rr->submit_deadline.armed == false)
                {
                    timer_deadline_arm(&rr->submit_deadline, now_ms, RR_SUBMIT_TIMEOUT_MS);
                }
                else if (timer_deadline_expired(&rr->submit_deadline, now_ms))
                {
                    rr_job_abort(rr);
                }
            }

            rr_job_step(rr);
        }
    }
}

/* ── callback ── */

/**
 * @brief Read Recovery 命令完成服务
 *
 * 不得同步等待（见 ftl_op.h）。按 job.stage 推进：切读重试模式 / 重试读 /
 * 恢复默认模式 / 邻居读；终态释放被托管的 pending 槽并让 host 读组结算。
 * 每条命令自己 release。
 *
 * @param ftl        实例
 * @param completion FC 完成状态
 * @param ctx        rr_handle_s *
 */
void ftl_read_recovery_op_callback(ftl_ctx_s *ftl, const fc_cmd_status_s *completion, void *ctx)
{
    // 形参由完成派发签名固定；release 下 ASSERT 裁空 ⇒ 显式丢弃（H30）。
    SSD_DISCARD(ftl);

    WORD      cmd_id = completion->cmd_id;
    fc_cmd_s *cmd    = fc_command_lookup(cmd_id);

    // ftl 恒非空（归属表早于逐实例 boot 设好，见 ftl_op.h）；NULL = 编程错误 ⇒
    // ASSERT 而非 if-guard：release 下解引用留现场，比静默吞完成可定位。

    rr_handle_s *rr = (rr_handle_s *)ctx;
    ASSERT(rr == &ftl->read_recovery_handle);

    // request 表项缺失（ctx 为 NULL）或本 job 已不在飞 ⇒ 孤儿/迟到的完成，只 release。
    // 正常路径不该出现：每条 RR 命令提交时都登记了 &ftl->read_recovery_handle，
    // 且只被 take 一次。
    if ((rr == NULL) || (rr->waiting == false))
    {
        fc_command_release(cmd->cmd_id);
        return;
    }

    rr->waiting = false;

    switch (rr->stage)
    {
        case RR_STAGE_READ:
            rr_read_handle_callback(rr, cmd, completion);
            break;

        default:
            // 纯计算 stage 不该有命令在飞；到此即状态机与簿记不一致。
            ASSERT(0);
            break;
    }

    fc_command_release(cmd->cmd_id);

    rr_job_step(rr);
}
