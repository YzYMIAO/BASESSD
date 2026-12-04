/* 主机请求表示与完成闸门。
 *
 * 策略下沉（对齐主流）：**plane 配对 / die-major 下发由 FTL 决定**——上层只给
 * 「起始 LBA + 长度 + 缓冲」，FTL 一次受理整条 host 请求并建一个完成组。
 * HIL 只负责：请求对象生命周期、host 可见状态、超时与迟到完成的闸门。
 * 出处：fc_nand_design.md §6.2.1/§6.2.2 —— HIL 拿到的是一条已解析的请求，
 * 访问哪些物理单元、数据怎么搬都是固件（FTL）的事。
 */

#include "assertion.h"
#include "controller.h"
#include "delay.h" /* delay_time_now_us（命令延迟直方图） */
#include "ftl_interface.h"
#include "lifetime.h" /* 终身计数：host 命令成功计数 */
#include "log.h"
#include "stats.h"

#include <string.h>

/* host 失败回执的限流日志（无命令池/队列依赖，统计关闭也保留）。 */
static log_ratelimit_s s_bad_status_log;

#if SSD_STATS_ENABLE
typedef struct HIL_REQUEST_STATISTICS_S
{
    DWORD        cmd_read;
    DWORD        cmd_write;
    DWORD        cmd_flush;
    DWORD        cmd_trim;
    DWORD        timeout;
    DWORD        bad_status;
    stats_hist_s cmd_us;     /* host 命令提交 → 完成 */
    stats_hist_s rd_page_us; /* 读 子操作 提交 → 数据就位（流式读） */
} hil_request_stats_s;

static hil_request_stats_s s_stats_hil;

#    define HIL_STATS_LIST(X)                  \
        X(cmd_read, STATS_U32, STATS_COUNTER)  \
        X(cmd_write, STATS_U32, STATS_COUNTER) \
        X(cmd_flush, STATS_U32, STATS_COUNTER) \
        X(cmd_trim, STATS_U32, STATS_COUNTER)  \
        X(timeout, STATS_U32, STATS_COUNTER)   \
        X(bad_status, STATS_U32, STATS_COUNTER)

#    define HIL_STATS_NAME(field, width, kind) \
        {STATS_NAME_STR(field), STATS_OFFSET(hil_request_stats_s, field), width, kind},
static const stats_name_s s_stats_hil_names[] = {
    HIL_STATS_LIST(HIL_STATS_NAME)};
#    undef HIL_STATS_NAME
#    define HIL_STATS_CHECK(field, width, kind) STATS_CHECK_FIELD(hil_request_stats_s, field, width);
HIL_STATS_LIST(HIL_STATS_CHECK)
#    undef HIL_STATS_CHECK

#    define HIL_STATS_HIST_LIST(X) \
        X(cmd_us)                  \
        X(rd_page_us)
#    define HIL_STATS_HIST_NAME(field) {STATS_NAME_STR(field), STATS_OFFSET(hil_request_stats_s, field)},
static const stats_hist_name_s s_stats_hil_hist_names[] = {
    HIL_STATS_HIST_LIST(HIL_STATS_HIST_NAME)};
#    undef HIL_STATS_HIST_NAME
STATS_CHECK_HIST_FIELD(hil_request_stats_s, cmd_us);
STATS_CHECK_HIST_FIELD(hil_request_stats_s, rd_page_us);
#endif /* SSD_STATS_ENABLE */

/** @brief 复位 host 失败回执的日志限流（controller init 调用一次）。 */
void ssd_request_log_init(void)
{
    log_ratelimit_init(&s_bad_status_log, LOG_RATE_SLOW_INTERVAL_MS);
}

/**
 * @brief 请求 opcode 的短名（日志用）
 *
 * @param opcode 请求类型
 * @return 稳定短名
 */
static const char *ssd_request_opcode_name(ssd_req_opcode_e opcode)
{
    switch (opcode)
    {
        case SSD_REQUEST_READ:
            return "read";
        case SSD_REQUEST_WRITE:
            return "write";
        case SSD_REQUEST_FLUSH:
            return "flush";
        case SSD_REQUEST_TRIM:
            return "trim";
        default:
            return "unknown";
    }
}

/**
 * @brief 完成状态的短名（日志用）
 *
 * @param status 聚合状态
 * @return 稳定短名
 */
static const char *ssd_request_status_name(ssd_status_e status)
{
    switch (status)
    {
        case SSD_STATUS_OK:
            return "ok";
        case SSD_STATUS_INVALID_ARGUMENT:
            return "invalid_argument";
        case SSD_STATUS_OUT_OF_RANGE:
            return "out_of_range";
        case SSD_STATUS_NO_SPACE:
            return "no_space";
        case SSD_STATUS_IO_ERROR:
            return "io_error";
        case SSD_STATUS_NOT_SUPPORTED:
            return "not_supported";
        case SSD_STATUS_BUSY:
            return "busy";
        case SSD_STATUS_TIMEOUT:
            return "timeout";
        default:
            return "unknown";
    }
}

/**
 * @brief FTL 组完成回调：转写 host 可见状态并置完成标志。
 *
 * 由组的完成通知（pend_group_maybe_finish）调用，一条 host 请求恰好一次；
 * 未超时时把 group_status 写回 completion_status 并置 complete_flag。
 *
 * @param ctx 父请求（ssd_req_s *）
 */
void ssd_request_group_complete(void *ctx)
{
    ssd_req_s *req = (ssd_req_s *)ctx;

    if (req->group_done != false)
    {
        ASSERT(false); /* FTL 组完成恰好一次 */
        return;
    }
    req->group_done = true;

    if (req->timed_out != false)
    {
        return; /* host 回执已发出，不得覆盖 TIMEOUT */
    }

    ssd_request_complete_now(req, req->group_status);

    if (req->group_status != SSD_STATUS_OK)
    {
        LOGE_RL(&s_bad_status_log, LOG_TAG_CTRL "host op=%s lba=%lu n=%lu status=%s", ssd_request_opcode_name(req->opcode), req->start_lba, req->block_count, ssd_request_status_name(req->group_status));
    }
#if SSD_STATS_ENABLE
    ssd_request_note_latency(req);
    if (req->group_status != SSD_STATUS_OK)
    {
        ssd_request_note_bad_status();
    }
#endif
#if SSD_STATS_PERSIST_ENABLE
    if (req->group_status == SSD_STATUS_OK)
    {
        switch (req->opcode)
        {
            case SSD_REQUEST_READ:
                lifetime_note_cmd(LIFETIME_CMD_READ);
                break;
            case SSD_REQUEST_WRITE:
                lifetime_note_cmd(LIFETIME_CMD_WRITE);
                break;
            case SSD_REQUEST_FLUSH:
                lifetime_note_cmd(LIFETIME_CMD_FLUSH);
                break;
            case SSD_REQUEST_TRIM:
                lifetime_note_cmd(LIFETIME_CMD_TRIM);
                break;
            default:
                ASSERT(false);
                break;
        }
    }
#endif
}

/* ── HIL 请求统计（模块自持；docs/design/common/statistics_design.md）──
 * 统计专用对象/表/函数在 SSD_STATS_ENABLE=0 时整体不编译。 */
#if SSD_STATS_ENABLE
/**
 * @brief HIL 请求统计注册（controller init 调用一次；幂等，重入会重置计数）
 */
void ssd_request_stats_register(void)
{
    memset(&s_stats_hil, 0, sizeof(s_stats_hil));
    stats_register("hil", STATS_INST_NONE, &s_stats_hil, s_stats_hil_names, STATS_ENTRY_COUNT(s_stats_hil_names));
    stats_register_hist("hil", STATS_INST_NONE, &s_stats_hil, s_stats_hil_hist_names, STATS_ENTRY_COUNT(s_stats_hil_hist_names));
}

/**
 * @brief 已受理的主机命令计数
 *
 * @param opcode 请求类型（READ / WRITE / FLUSH / TRIM）
 */
void ssd_request_note_cmd(ssd_req_opcode_e opcode)
{
    switch (opcode)
    {
        case SSD_REQUEST_READ:
            STATS_INC(s_stats_hil.cmd_read);
            break;
        case SSD_REQUEST_WRITE:
            STATS_INC(s_stats_hil.cmd_write);
            break;
        case SSD_REQUEST_FLUSH:
            STATS_INC(s_stats_hil.cmd_flush);
            break;
        case SSD_REQUEST_TRIM:
            STATS_INC(s_stats_hil.cmd_trim);
            break;
        default:
            ASSERT(false);
            break;
    }
}

/** @brief host 超时回执计数（ssd_request_mark_timeout 调用） */
void ssd_request_note_timeout(void)
{
    STATS_INC(s_stats_hil.timeout);
}

/** @brief 异步完成回执为失败（非 OK、非 TIMEOUT）的计数 */
void ssd_request_note_bad_status(void)
{
    STATS_INC(s_stats_hil.bad_status);
}

/**
 * @brief 记录一次请求的完成延迟（只记一次）
 *
 * @param request 请求（start_timed 为 false 时直接返回）
 */
void ssd_request_note_page_latency(const ssd_req_s *request, DWORD us)
{
    if ((request != NULL) && (request->start_timed != false))
    {
        stats_hist_observe(&s_stats_hil.rd_page_us, us);
    }
}

void ssd_request_note_latency(ssd_req_s *request)
{
    if (request->start_timed == false)
    {
        return;
    }

    DWORD now_us = 0U;

    if (delay_time_now_us(&now_us) != false)
    {
        stats_hist_observe(&s_stats_hil.cmd_us, now_us - request->start_us);
    }
    request->start_timed = false;
}
#endif /* SSD_STATS_ENABLE */

/**
 * @brief 标记 host 侧超时（只改可见状态；FTL 在飞资源由 can_release 判定）
 *
 * 幂等：已标记过的请求直接返回——USB 前端在 `timed_out && !ack_sent` 时
 * 会再次调用本函数补发回执，重复标记不得重复计数或改状态。
 *
 * @param request 请求（非空）
 */
void ssd_request_mark_timeout(ssd_req_s *request)
{
    ASSERT(request != NULL);

    if (request->timed_out != false)
    {
        return;
    }
#if SSD_STATS_ENABLE
    ssd_request_note_timeout();
#endif
    request->timed_out = true;
    ssd_request_complete_now(request, SSD_STATUS_TIMEOUT);
}

/**
 * @brief 同步完成一个请求：先写 host 可见状态，再置完成标志（I3）。
 *
 * @param request 请求（非空）
 * @param status  host 可见状态
 */
void ssd_request_complete_now(ssd_req_s *request, ssd_status_e status)
{
    ASSERT(request != NULL);

    request->completion_status = status;
    request->complete_flag     = true;
}
