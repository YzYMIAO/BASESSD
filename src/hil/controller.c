/*
 * controller.c — HIL Controller：生命周期、入口校验与 FLUSH/TRIM 异步命令
 *
 * 职责：维护 controller 状态机；校验 host 请求并交给设备级 FTL 受理；
 * FLUSH/TRIM 作为单飞行异步 job 每轮推进；不实现 FTL 映射 / GC 策略。
 */
#include "controller.h"

#include "assertion.h"
#include "delay.h"    /* delay_time_now_us：请求延迟统计 */
#include "lifetime.h" /* 终身计数：FLUSH / TRIM 成功计数 */
#include "log.h"
#include "timer.h" /* timer_deadline_s / timer_time_due：请求级 deadline */

#include <stddef.h>
#include <string.h>

static DWORD ssd_controller_die_run_end(DWORD lba, DWORD lba_limit);

/**
 * @brief 推进全部 present die 的 FLUSH job；全部完成时回执 flush_req。
 *
 * @param controller Controller 上下文
 */
static void ssd_controller_flush_service(ssd_ctl_s *controller)
{
    if (controller->flush_req == NULL)
    {
        return;
    }

    BOOL all_done = true;

    /* 先推进**全部** present die 再判完成：某一 LUN 后端未完成时直接 return 会让后面的后端
     * 永远得不到推进（多 LUN 后端下 FLUSH 卡死）。 */
    for (BYTE die = 0U; die < DIE_MAX; die++)
    {
        ftl_ctx_s *fftl = ftl_ctx_get(die);

        ASSERT(fftl != NULL);

        if (!ftl_flush_step(fftl))
        {
            all_done = false;
        }
    }

    if (!all_done)
    {
        return; /* 还有 LUN 后端没落定：下一轮继续 */
    }

    /* 全部 LUN 后端完成：按 HIL 完成通道回执（complete_flag / status_out）。
     * 已超时的请求保留 host 侧 TIMEOUT，不被迟到完成覆盖。 */
    if (controller->flush_req->timed_out == false)
    {
        ssd_request_complete_now(controller->flush_req, SSD_STATUS_OK);
        lifetime_note_cmd(LIFETIME_CMD_FLUSH);
    }
#if SSD_STATS_ENABLE
    ssd_request_note_latency(controller->flush_req);
#endif
    controller->flush_req = NULL;
}

/**
 * @brief 以给定状态完成当前 TRIM 请求并清空 trim.req。
 *
 * @param controller Controller 上下文
 * @param status     回执状态
 */
static void ssd_controller_trim_complete(ssd_ctl_s *controller, ssd_status_e status)
{
    /* 已超时的请求保留 host 侧 TIMEOUT，不被迟到完成覆盖。 */
    if (controller->trim.req->timed_out == false)
    {
        ssd_request_complete_now(controller->trim.req, status);
#if SSD_STATS_ENABLE
        if (status != SSD_STATUS_OK)
        {
            ssd_request_note_bad_status();
        }
#endif
        if (status == SSD_STATUS_OK)
        {
            lifetime_note_cmd(LIFETIME_CMD_TRIM);
        }
    }
#if SSD_STATS_ENABLE
    ssd_request_note_latency(controller->trim.req);
#endif
    controller->trim.req     = NULL;
    controller->trim.started = false;
}

/**
 * @brief 按 die 段推进在飞 TRIM（begin/step），全部完成时回执 trim.req。
 *
 * @param controller Controller 上下文
 */
static void ssd_controller_trim_service(ssd_ctl_s *controller)
{
    if (controller->trim.req == NULL)
    {
        return;
    }

    const DWORD end = controller->trim.req->start_lba + controller->trim.req->block_count;

    if (controller->trim.lba >= end)
    {
        ssd_controller_trim_complete(controller, SSD_STATUS_OK);
        return;
    }

    const DWORD run_end = ssd_controller_die_run_end(controller->trim.lba, end);
    ftl_ctx_s  *tftl    = ftl_ctx_get(ftl_lba_region_owner_die(controller->trim.lba));

    if (!controller->trim.started)
    {
        const DWORD        lba   = controller->trim.lba;
        const DWORD        count = run_end - controller->trim.lba;
        const ftl_status_e bst   = ftl_trim_begin(tftl, lba, count);

        if (bst == FTL_AGAIN)
        {
            return; /* 该 LUN 后端已有 job：下一轮重试 */
        }
        if (bst != FTL_OK)
        {
            ssd_controller_trim_complete(controller, SSD_STATUS_IO_ERROR);
            return;
        }
        controller->trim.started = true;
    }

    const ftl_status_e st = ftl_trim_step(tftl);

    if (st == FTL_AGAIN)
    {
        return; /* 本轮未完成：下一轮继续 */
    }
    if (st != FTL_OK)
    {
        ssd_controller_trim_complete(controller, SSD_STATUS_IO_ERROR);
        return;
    }

    controller->trim.started = false;
    controller->trim.lba     = run_end;

    if (controller->trim.lba >= end)
    {
        ssd_controller_trim_complete(controller, SSD_STATUS_OK);
    }
}

/**
 * @brief 从 lba 起、同一 die 内最长连续 LBA 段的结束（TRIM 分步用）。
 *
 * @param lba       起点（全局 LBA）
 * @param lba_limit 上界（开区间）
 * @return 本段结束（> lba，<= lba_limit）
 */
static DWORD ssd_controller_die_run_end(DWORD lba, DWORD lba_limit)
{
    ASSERT(lba < lba_limit);

    // TRIM 按 **L2P region owner** 分段（映射落点），不是 data die；data die 来自 PBA。
    const BYTE owner = ftl_lba_region_owner_die(lba);
    DWORD      end   = lba + 1U;

    while ((end < lba_limit) && (ftl_lba_region_owner_die(end) == owner))
    {
        end++;
    }

    return end;
}

/**
 * @brief host 写是否允许启动（写背压）
 *
 * @param controller Controller 上下文（必须 READY）
 * @param lba        写起始 LBA
 * @return true 允许；false 暂缓
 */
BOOL ssd_controller_write_is_admitted(DWORD lba)
{
    ftl_ctx_s *ftl = ftl_ctx_get(ftl_lba_region_owner_die(lba));

    ASSERT(ftl != NULL);

    return ftl_host_write_is_admitted(ftl);
}

/**
 * @brief Controller 最小状态机（C1）
 *
 * 管理 RESET → INITIALIZING → READY / FAILED 转换：
 *   · ssd_controller_init 的槽位校验结果驱动转换：全部通过 → READY，
 *     任一槽位缺失/拓扑不符 → FAILED（终态）；
 *   · READY → FAILED 预留给运行时致命错误（当前无调用点）；
 *   · 非法转换直接忽略（保持现态）。
 *
 * SHUTDOWN 不在枚举内（学习主控无热移除/优雅掉电退出路径）；若后续加枚举值，
 * 只扩展本函数的转换表，不动调用方。
 *
 * @param controller Controller 上下文（NULL 时安全返回）
 * @param next_state 目标状态
 */
void ssd_controller_state_transition(ssd_ctl_s *controller, ssd_ctrl_state_e next_state)
{
    ssd_ctrl_state_e prev_state;

    ASSERT(controller != NULL);

    prev_state = controller->state;

    switch (controller->state)
    {
        case SSD_CONTROLLER_RESET:
            /* boot 起点：RESET → INITIALIZING（ssd_controller_init 入口） */
            if (next_state == SSD_CONTROLLER_INITIALIZING)
            {
                controller->state = next_state;
            }
            break;

        case SSD_CONTROLLER_INITIALIZING:
            /* 槽位校验结束：全部通过 → READY；任一失败 → FAILED */
            if ((next_state == SSD_CONTROLLER_READY) || (next_state == SSD_CONTROLLER_FAILED))
            {
                controller->state = next_state;
            }
            break;

        case SSD_CONTROLLER_READY:
            /* 运行时致命错误 → FAILED（当前无调用点，保留语义） */
            if (next_state == SSD_CONTROLLER_FAILED)
            {
                controller->state = next_state;
            }
            break;

        case SSD_CONTROLLER_FAILED:
        default:
            /* FAILED 为终态，不响应任何转换 */
            break;
    }

    /* FAILED 是终态，进入即宣告 controller 不可用；在此单点留痕 */
    LOGE_IF((prev_state != SSD_CONTROLLER_FAILED) && (controller->state == SSD_CONTROLLER_FAILED), LOG_TAG_CTRL "state -> FAILED\r\n");
}

/**
 * @brief 初始化 Controller，按 compact die 号校验 FTL 后端拓扑。
 *
 * 前 DIE_MAX 项 lun_by_die[die] 必须非空，且后端 topo 必须与 die 表分解出的
 * (ch,ce,lun) 一致；校验后不保存该表，同时清零 host 请求表。
 *
 * @param controller Controller 上下文
 * @param lun_by_die die → LUN 后端指针表（前 DIE_MAX 项有效）
 * @return SSD_STATUS_OK               成功
 *         SSD_STATUS_INVALID_ARGUMENT 入参非法 / 槽位缺失 / 拓扑不符
 */
ssd_status_e ssd_controller_init(ssd_ctl_s *controller, ftl_ctx_s *const *lun_by_die)
{
    ASSERT(controller != NULL);
    ASSERT(lun_by_die != NULL);

    ssd_request_log_init();

#if SSD_STATS_ENABLE
    ssd_request_stats_register();
#endif

    controller->flush_req    = NULL;
    controller->trim.req     = NULL;
    controller->trim.lba     = 0U;
    controller->trim.started = false;
    controller->host_lba_max = FTL_LBA_MAX;

    ssd_host_io_table_init(&controller->host_req_table);

    /* 重复 init：状态机忽略 READY→INITIALIZING，成功时保持 READY；这里只清空
     * 请求表（供 UT / 设备重初始化使用）。 */

    /* 逐个 die 校验 LUN 后端：当前实现要求每个 die 槽非空（稀疏拓扑尚未
     * 实现；firmware 侧按 DIE_MAX 遍历 flush / trim）。
     * 状态机（C1）：入口 RESET → INITIALIZING，校验结果驱动 READY/FAILED。 */
    ssd_controller_state_transition(controller, SSD_CONTROLLER_INITIALIZING);

    for (BYTE die = 0U; die < DIE_MAX; die++)
    {
        const BYTE ch   = die_2_ch(die);
        const BYTE ce   = die_2_ce(die);
        const BYTE lun  = die_2_lun(die);
        ftl_ctx_s *slot = lun_by_die[die];

        if (slot == NULL)
        {
            LOGE(LOG_TAG_CTRL "init failed: null FTL slot die=%hhu ch=%hhu ce=%hhu lun=%hhu\r\n", die, ch, ce, lun);
            ssd_controller_state_transition(controller, SSD_CONTROLLER_FAILED);
            return SSD_STATUS_INVALID_ARGUMENT;
        }

        /* die 索引必须等于后端绑定拓扑：保证 LBA 归属与芯片定位语义一致 */
        const ftl_topo_s *topo = ftl_topo_get(slot);

        if ((topo->ch != ch) || (topo->ce != ce) || (topo->lun != lun))
        {
            LOGE(LOG_TAG_CTRL "init failed: topo mismatch die=%hhu slot ch=%u ce=%u lun=%u expected ch=%u ce=%u lun=%u\r\n", die, topo->ch, topo->ce, topo->lun, ch, ce, lun);
            ssd_controller_state_transition(controller, SSD_CONTROLLER_FAILED);
            return SSD_STATUS_INVALID_ARGUMENT;
        }
    }

    ssd_controller_state_transition(controller, SSD_CONTROLLER_READY);
    return SSD_STATUS_OK;
}

/**
 * @brief 查询请求是否完成。
 *
 * @param request 请求（非空；NULL 是调用者契约错误）
 * @return true = 完成；false = 未完成
 */
BOOL ssd_controller_is_complete(const ssd_req_s *request)
{
    ASSERT(request != NULL);

    const BOOL complete = (request->complete_flag != false);

    return complete;
}

/**
 * @brief 超时后请求是否已可安全释放
 *
 * @param controller Controller 上下文
 * @param request    请求（非空）
 * @return true = 已无 FTL / controller 引用
 */
BOOL ssd_controller_request_can_release(const ssd_ctl_s *controller, const ssd_req_s *request)
{
    ASSERT(controller != NULL);
    ASSERT(request != NULL);

    const BOOL group_done = (request->group_done != false);
    const BOOL flush_done = (controller->flush_req != request);
    const BOOL trim_done  = (controller->trim.req != request);

    switch (request->opcode)
    {
        case SSD_REQUEST_READ:
        case SSD_REQUEST_WRITE:
            return group_done;

        case SSD_REQUEST_FLUSH:
            return flush_done;

        case SSD_REQUEST_TRIM:
            return trim_done;

        default:
            /* 未知 opcode 不得当作可释放：释放后 FTL 可能仍持有 request。 */
            ASSERT(false);
            return false;
    }
}

/**
 * @brief 指定请求是否仍是 controller 在飞的 FLUSH。
 *
 * @param controller Controller 上下文
 * @param request    请求
 * @return true = 该请求仍是 controller->flush_req
 */
BOOL ssd_controller_flush_is_inflight(const ssd_ctl_s *controller, const ssd_req_s *request)
{
    ASSERT(controller != NULL);
    ASSERT(request != NULL);

    const BOOL inflight = (controller->flush_req == request) ? true : false;

    return inflight;
}

/**
 * @brief host LBA 区间是否落在设备容量内。
 *
 * 区间为 [lba, lba + count)，count > 0。
 *
 * @param controller Controller 上下文
 * @param lba        起始 LBA
 * @param count      连续 LBA 数
 * @return true = 完整落在 [0, host_lba_max)；false = 非法/越界
 */
BOOL ssd_controller_lba_range_ok(const ssd_ctl_s *controller, DWORD lba, DWORD count)
{
    /* 容量口径 = 运行时 host_lba_max（已扣实际坏块），不是编译期 FTL_LBA_MAX。
     * 先判起点，再用减法判终点，避免 lba + count 在 DWORD 上回绕。 */
    const DWORD max = ssd_controller_host_lba_max(controller);

    if ((count == 0U) || (lba >= max))
    {
        return false;
    }

    const DWORD remain   = max - lba;
    const BOOL  in_range = (count <= remain);

    return in_range;
}

/**
 * @brief 提交一条 host 请求（READ/WRITE/FLUSH/TRIM）。
 *
 * READ/WRITE 由设备级 FTL 一次受理；FLUSH/TRIM 只登记并启动异步 job。
 * 请求对象必须活到 complete_flag 置 1。
 *
 * @param controller Controller 上下文（必须 READY）
 * @param request    主机请求
 * @return SSD_STATUS_OK               已受理（错误异步回执）
 *         SSD_STATUS_INVALID_ARGUMENT 状态/缓冲/长度非法
 *         SSD_STATUS_OUT_OF_RANGE     LBA 区间越界
 *         SSD_STATUS_BUSY             FLUSH/TRIM 单飞行冲突
 *         SSD_STATUS_NOT_SUPPORTED    未知 opcode
 */
ssd_status_e ssd_controller_submit(ssd_ctl_s *controller, ssd_req_s *request)
{
    ASSERT(controller != NULL);
    ASSERT(request != NULL);

#if SSD_STATS_ENABLE
    request->start_timed = delay_time_now_us(&request->start_us);
#endif

    if (controller->state != SSD_CONTROLLER_READY)
    {
        LOGW(LOG_TAG_CTRL "submit rejected: state=%d\r\n", controller->state);

        /* 非 READY 归 INVALID_ARGUMENT：USB 前端在提交前已做 ready 检查；这里
         * 沿用既有拒绝码，避免新增状态码改变前端 status→sense 映射。
         * 同步拒绝也要把请求标成完成：轮询型调用者不会因为返回码而跳过 poll。 */
        ssd_request_complete_now(request, SSD_STATUS_INVALID_ARGUMENT);
        return SSD_STATUS_INVALID_ARGUMENT;
    }

    /* 主机 IO 到来后的后台让归属 ftl_service 的档位判定（pending/groups → IDLE/
     * NORMAL/BUSY）承担；Controller 只负责受理，不维护调度钩子。 */

    /* 清零完成标志 / 状态聚合；重新 arm 命令执行 deadline */
    request->complete_flag     = false;
    request->completion_status = SSD_STATUS_OK;
    request->group_status      = SSD_STATUS_OK;
    request->group_done        = false;
    request->timed_out         = false;

    const DWORD now_ms = platform_now_ms();
    timer_deadline_arm(&request->deadline, now_ms, SSD_REQUEST_TIMEOUT_MS);

    /* 组装 IO 请求模板（lba/buffer 由各路径覆盖）。
     * status_out 是 FTL 组完成写入口；指向 group_status，由 group_complete 回调在未超时时
     * 转成 host 可见的 completion_status（迟到完成不得覆盖 TIMEOUT）。 */
    request->io.complete_flag   = NULL;
    request->io.status_out      = &request->group_status;
    request->io.on_complete     = NULL;
    request->io.on_complete_ctx = NULL;

    switch (request->opcode)
    {
        case SSD_REQUEST_READ:
        case SSD_REQUEST_WRITE:
            /* HIL 入口统一校验 LBA 范围（H29：host 入口是不可信输入）。USB/CLI
             * 前端也各自检查；这里再收一次，保证直接调用 controller 的测试/新前端
             * 不会把越界 LBA 交给 FTL（FTL 只按编译期上限检查，不知道运行时容量）。 */
            if (request->block_count == 0U)
            {
                ssd_request_complete_now(request, SSD_STATUS_INVALID_ARGUMENT);
                return SSD_STATUS_INVALID_ARGUMENT;
            }
            if (!ssd_controller_lba_range_ok(controller, request->start_lba, request->block_count))
            {
                ssd_request_complete_now(request, SSD_STATUS_OUT_OF_RANGE);
                return SSD_STATUS_OUT_OF_RANGE;
            }

            /* 数据缓冲必须存在：READ 回填 / WRITE 数据源都从这里走（H29）。 */
            if (request->buffer == NULL)
            {
                LOGE(LOG_TAG_CTRL "null data buffer count=%lu\r\n", request->block_count);
                ssd_request_complete_now(request, SSD_STATUS_INVALID_ARGUMENT);
                return SSD_STATUS_INVALID_ARGUMENT;
            }

            /* 缓冲容量校验：block_count 个映射单元 × 512B 必须不超过调用者给的
             * buffer_size（CW 级映射下 1 个 LBA = 1 个 CW = 512B 扇区，不是 2KB 页）。
             * 真实隐患：wr 0 64 会写爆 CLI 的 g_wr_buf。
             * ⚠ 保留 `(size_t)`：先加宽再相乘，避免 32 位运算溢出后绕过本检查
             *   （H44 的「刻意加宽避免溢出」例外）。 */
            if (request->buffer_size < ((size_t)request->block_count * FTL_IU_BYTES))
            {
                LOGE(LOG_TAG_CTRL "buffer too small count=%lu need=%zu have=%zu\r\n", request->block_count, (size_t)request->block_count * FTL_IU_BYTES, request->buffer_size);
                ssd_request_complete_now(request, SSD_STATUS_INVALID_ARGUMENT);
                return SSD_STATUS_INVALID_ARGUMENT;
            }

            /* 设备级 FTL 一次受理整条 host 请求；HIL 不再按实例切子请求。
             * 一个 host request = FTL 一个 group；完成回调写回 completion_status。 */
            request->group_status       = SSD_STATUS_OK;
            request->io.lba             = request->start_lba;
            request->io.buffer          = request->buffer;
            request->io.count           = request->block_count;
            request->io.complete_flag   = NULL; /* 由 on_complete 统一置父请求 */
            request->io.status_out      = &request->group_status;
            request->io.on_complete     = ssd_request_group_complete;
            request->io.on_complete_ctx = request;
            // 读完成顺序在多 die 下是 die-major：USB 流式读按 ready_mask 只交付
            // **全局 LBA 前缀**，乱序完成不会越过未就绪段。
            request->io.read_ready      = request->on_page_ready;
            request->io.read_ready_ctx  = request->on_page_ready_ctx;

            const ftl_status_e fst = (request->opcode == SSD_REQUEST_WRITE) ? ftl_submit_write(&request->io)
                                                                            : ftl_submit_read(&request->io);

            if (fst == FTL_OK)
            {
#if SSD_STATS_ENABLE
                ssd_request_note_cmd(request->opcode);
#endif
                return SSD_STATUS_OK; /* 最终状态只经 complete_flag 异步回执 */
            }

            const ssd_status_e fail_status = (fst == FTL_AGAIN) ? SSD_STATUS_BUSY : SSD_STATUS_IO_ERROR;

            ssd_request_complete_now(request, fail_status);
            return fail_status;

        case SSD_REQUEST_TRIM:
            /* TRIM 是**异步命令**：submit 只登记范围，ssd_controller_service 每轮
             * 按 die 段调 ftl_trim_begin/step；完成后置 complete_flag。
             * 单飞行：同类请求已有一条在飞时返回 BUSY。 */
            if (controller->trim.req != NULL)
            {
                ssd_request_complete_now(request, SSD_STATUS_BUSY);
                return SSD_STATUS_BUSY;
            }
            if (request->block_count == 0U)
            {
                ssd_request_complete_now(request, SSD_STATUS_INVALID_ARGUMENT);
                return SSD_STATUS_INVALID_ARGUMENT;
            }
            if (!ssd_controller_lba_range_ok(controller, request->start_lba, request->block_count))
            {
                ssd_request_complete_now(request, SSD_STATUS_OUT_OF_RANGE);
                return SSD_STATUS_OUT_OF_RANGE;
            }

            controller->trim.req       = request;
            controller->trim.lba       = request->start_lba;
            controller->trim.started   = false;
            request->completion_status = SSD_STATUS_OK;
#if SSD_STATS_ENABLE
            ssd_request_note_cmd(request->opcode);
#endif
            break;

        case SSD_REQUEST_FLUSH:
            /* FLUSH 是**异步命令**：提交只登记请求并启动各 LUN 后端的
             * flush job，立即返回；完成由 ssd_controller_service 每轮推进后置
             * complete_flag。这样 host 回调（tud_task 内）不再自旋，USB 事件
             * 队列不会被饿死。单飞行：同类请求已有一条在飞时返回 BUSY。 */
            if (controller->flush_req != NULL)
            {
                ssd_request_complete_now(request, SSD_STATUS_BUSY);
                return SSD_STATUS_BUSY;
            }

            {
                for (BYTE die = 0U; die < DIE_MAX; die++)
                {
                    ftl_ctx_s *fftl = ftl_ctx_get(die);

                    /* present die 由 ssd_controller_init 绑满，恒非空 */
                    ASSERT(fftl != NULL);
                    ftl_flush_begin(fftl);
                }
            }

            controller->flush_req      = request;
            request->completion_status = SSD_STATUS_OK;
#if SSD_STATS_ENABLE
            ssd_request_note_cmd(request->opcode);
#endif
            break;

        default:
            ssd_request_complete_now(request, SSD_STATUS_NOT_SUPPORTED);
            break;
    }

    return request->completion_status;
}

/**
 * @brief 推进 Controller 的异步命令（FLUSH / TRIM）。
 *
 * 主循环每轮调用一次（FTL 服务之后、USB 任务之前）；无在飞命令时立即返回。
 *
 * @param controller Controller 上下文
 */
void ssd_controller_service(ssd_ctl_s *controller)
{
    ASSERT(controller != NULL);

    /* 请求级 deadline：FLUSH 可撤销；TRIM 没有 host 侧 cancel 接口，超时后
     * 中止该 LUN 后端的 TRIM job 并立即摘掉 trim.req（前端据此 reclaim）。 */
    const DWORD now_ms = platform_now_ms();

    if (controller->flush_req != NULL)
    {
        if ((controller->flush_req->timed_out == false) && (timer_deadline_expired(&controller->flush_req->deadline, now_ms) != false))
        {
            const DWORD overdue_ms = now_ms - controller->flush_req->deadline.at;

            LOGW(LOG_TAG_CTRL "FLUSH timeout (overdue %lums)\r\n", overdue_ms);
            ssd_request_mark_timeout(controller->flush_req);
        }

        if (controller->flush_req->timed_out != false)
        {
            ssd_controller_cancel_flush(controller);
        }
    }

    if (controller->trim.req != NULL)
    {
        if ((controller->trim.req->timed_out == false) && (timer_deadline_expired(&controller->trim.req->deadline, now_ms) != false))
        {
            const DWORD overdue_ms = now_ms - controller->trim.req->deadline.at;

            LOGW(LOG_TAG_CTRL "TRIM timeout (overdue %lums)\r\n", overdue_ms);
            ssd_request_mark_timeout(controller->trim.req);
        }

        if (controller->trim.req->timed_out != false)
        {
            if (controller->trim.started != false)
            {
                ftl_ctx_s *tftl = ftl_ctx_get(ftl_lba_region_owner_die(controller->trim.lba));

                ASSERT(tftl != NULL);
                ftl_trim_abort(tftl);
            }

            /* host 回执已给；TRIM job 已中止，立即摘指针让前端 reclaim。 */
            controller->trim.req     = NULL;
            controller->trim.started = false;
        }
    }

    ssd_controller_flush_service(controller);
    ssd_controller_trim_service(controller);
}

/**
 * @brief 放弃在飞的 FLUSH 回执（host 复位 / 拔出）。
 *
 * 摘掉 flush_req 并清各 LUN 后端的 flush job 标志；在飞数据操作不回滚。
 *
 * @param controller Controller 上下文
 */
void ssd_controller_cancel_flush(ssd_ctl_s *controller)
{
    ASSERT(controller != NULL);

    /* 摘回执指针 + 清各 LUN 后端的 job 标志：避免旧 job 在请求对象被复用后才完成，
     * 把回执写到新请求上。在飞的数据操作有自己的服务路径，不需要回滚。 */
    controller->flush_req = NULL;

    for (BYTE die = 0U; die < DIE_MAX; die++)
    {
        ftl_ctx_s *ftl = ftl_ctx_get(die);

        ASSERT(ftl != NULL);
        ftl_flush_abort(ftl);
    }
}
