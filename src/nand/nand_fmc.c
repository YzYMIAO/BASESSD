/*
 * nand_fmc.c — STM32H743 FMC 控制器 NAND 后端
 *
 * 职责：将 fc 的 UOP 引擎 发出的 UOP 微指令映射为 FMC NAND Bank3 的
 *       命令/地址/数据窗口访问；页数据固定走 MDMA，< CW_SIZE 小传输走 PIO。
 *
 * 本文件是 fc 的 UOP 引擎 的一个 backend 实现：
 *   fc_uop_engine_step() → g_nand_fmc_handlers[uop->type]() → FMC 窗口写
 *
 * 数据流（读/写）：
 *   fc_nand_* (src/fc/fc_nand_engine.c)
 *     → fc 的 UOP 引擎 (uop 解释器)
 *     → 本文件 handler（命令/地址；数据阶段交给 nand_data_ops）
 *
 * 涉及硬件外设：
 *   - FMC（Flexible Memory Controller）NAND Bank3 内存映射窗口
 *   - RB# GPIO（GPIOD PIN6，busy/ready 指示）
 *
 * 时序来源：nand_fmc_timing_s（MT29 数据手册参数，见 nand_fmc.h / devices/mt29f___g08a.c）。
 */

#include "nand_fmc.h"

#include "assertion.h"
#include "delay.h"
#include "dma.h"
#include "log.h"
#include "nand_debug.h"
#include "nand_device.h"
#include "nand_fmc_dma.h"
#include "onfi_1_0.h"

#include <stddef.h>
#include <string.h>

/* ── FMC 后端实例（按 target）──
 * 每个 (ch,ce) 一个实例；同 bank 的各 LUN 共享窗口，LUN 由 PAA 行地址表达。
 * handlers 是 const 表，context 指向该 target 的 config；每事务可变状态在
 * fc_uop_engine_state_s，不在 backend，故多 target 并发安全。 */
static nand_fmc_instance_s g_nand_fmc_instances[CH_NUM][CE_NUM];

/* 每个 FMC bank 一个数据窗口；同 bank 的 target 共享它，数据阶段必须串行，
 * 不同 bank 可并行。当前板上只有一个 Bank3（bus=0）。 */
static volatile BYTE s_fmc_data_busy[NAND_FMC_BUS_MAX];

/*
 * 推进一次数据阶段：首次填 xfer 并 start，之后 poll。
 *
 * 未完成返回 NOT_READY，由 UOP 引擎让出；终态释放总线。总线守按 FMC bank
 * 分桶：同 bank 共享数据窗口必须串行，不同 bank 可并行。
 */
static nand_result_e nand_fmc_data_step(const nand_fmc_cfg_s *config, nand_data_xfer_s *xfer, nand_data_dir_e dir, const nand_data_seg_s *segs, BYTE seg_count, DWORD total_len)
{
    /* 页数据（≥1 CW）固定走 MDMA；READ_ID / 参数页 / Feature 等小传输的缓冲
     * 可能是栈或 DTCM，MDMA 不可见/需缓存维护，固定走 PIO。 */
    const nand_data_ops_s *ops = (total_len >= CW_SIZE) ? &g_nand_data_ops_mdma : &g_nand_data_ops_pio;

    ASSERT(ops != NULL);
    ASSERT(xfer != NULL);
    ASSERT(segs != NULL);
    ASSERT((seg_count > 0U) && (seg_count <= NAND_DATA_SEG_MAX));
    ASSERT(total_len > 0U);

    const BYTE bus = config->bus;

    if (bus >= NAND_FMC_BUS_MAX)
    {
        return NAND_RESULT_INVALID_ARGUMENT;
    }

    if (xfer->started == 0U)
    {
        if (xfer->waiting == 0U)
        {
            memset(xfer, 0, sizeof(*xfer));
            xfer->dir           = dir;
            xfer->fmc_data      = config->data;
            xfer->seg_count     = seg_count;
            xfer->total_len     = total_len;
            xfer->timeout_ms    = config->dma_timeout_ms;
            xfer->wait_start_ms = delay_now_ms();
            xfer->waiting       = 1U;

            for (BYTE s = 0U; s < seg_count; s++)
            {
                ASSERT(segs[s].buf != NULL);
                ASSERT(segs[s].len > 0U);
                xfer->seg[s] = segs[s];
            }
        }

        if (s_fmc_data_busy[bus] != 0U)
        {
            if ((delay_now_ms() - xfer->wait_start_ms) >= xfer->timeout_ms)
            {
                xfer->waiting = 0U;
                return NAND_RESULT_TIMEOUT;
            }
            return NAND_RESULT_NOT_READY;
        }
        s_fmc_data_busy[bus] = 1U;

        if (dir == NAND_DATA_DIR_MEM_TO_FMC)
        {
            __DSB(); /* CPU 已填好 FC buffer：等写完成再让 MDMA 读 */
        }

        const nand_result_e st = ops->start(config->data_ctx, xfer);

        if (st != NAND_RESULT_OK)
        {
            s_fmc_data_busy[bus] = 0U;

            if (st != NAND_RESULT_NOT_READY)
            {
                xfer->waiting = 0U;
                return st;
            }
            if ((delay_now_ms() - xfer->wait_start_ms) >= xfer->timeout_ms)
            {
                xfer->waiting = 0U;
                return NAND_RESULT_TIMEOUT;
            }
            return NAND_RESULT_NOT_READY; /* 资源忙，下次重试 */
        }
        xfer->started = 1U;
        xfer->waiting = 0U;
    }

    const nand_result_e st = ops->poll(config->data_ctx, xfer);

    if (st == NAND_RESULT_NOT_READY)
    {
        return NAND_RESULT_NOT_READY;
    }

    if (st == NAND_RESULT_OK)
    {
        __DMB(); /* MDMA 已写完 FC buffer：后续 CPU 读必须看到新数据 */
    }

    xfer->started        = 0U;
    s_fmc_data_busy[bus] = 0U;

    if (st != NAND_RESULT_OK)
    {
        ops->abort(config->data_ctx, xfer);
    }
    return st;
}

/**
 * @brief 地址窗口写入值的显式窄化（FMC 地址窗口是 byte 宽）
 *
 * @param value 32 位地址值
 * @return 低 8 位
 */
static BYTE nand_fmc_address_byte(DWORD value)
{
    return (BYTE)value;
}

/**
 * @brief 取 request->row[plane] 的指定字节（plane 由 UOP operand 指定）
 *
 * @param request 命令请求
 * @param uop     ROW_* 微指令（operand = plane 下标）
 * @param shift   字节偏移（0/8/16）
 * @param out     输出：对应地址字节
 * @return true = operand 在 row[] 范围内；false = plane 下标越界
 */
static BOOL nand_fmc_row_byte(const nand_cmd_req_s *request, const nand_uop_s *uop, BYTE shift, BYTE *out)
{
    if (uop->operand >= NAND_PLANE_MAX)
    {
        return false;
    }

    *out = nand_fmc_address_byte(request->row[uop->operand] >> shift);
    return true;
}

/**
 * @brief 写 FMC 命令/地址窗口并在写后等待写缓冲排空
 *
 * FMC 命令/地址窗口写进入 STM32H743 AXI write buffer；连续写同一窗口
 * 可能被合并或重排。写后 DMB 保证本次周期先到达 FMC，再执行下一条 UOP。
 *
 * @param window FMC command/address 窗口
 * @param value  窗口字节
 */
static void nand_fmc_write_window(volatile BYTE *window, BYTE value)
{
    *window = value;
    __DMB();
}

/**
 * @brief 轮询 RB# 等待 NAND ready（WAIT_READY）
 *
 * 非阻塞: RB# LOW 时只观察一次并让出，由 fc UOP 引擎的 wait_timeout 计时。
 * 每次让出前 delay 1 us，避免同步初始化路径退化成纯忙转。
 *
 * @param timing 不使用（超时由引擎按 busy_timeout_us 统一判定）
 * @return NAND_RESULT_OK / NAND_RESULT_NOT_READY
 */
static nand_result_e nand_fmc_exec_wait_ready(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(uop);
    SSD_DISCARD(request);
    SSD_DISCARD(timing);
    SSD_DISCARD(completion);

    /* RB# HIGH → NAND 已 ready（极短的 busy 或无 busy） */
    if (HAL_GPIO_ReadPin(config->rb_port, config->rb_pin) != 0U)
    {
        return NAND_RESULT_OK;
    }

    /* RB# LOW → 让出给调度器/其他 LUN；下一次 step 再检查。 */
    delay_us(1U);
    return NAND_RESULT_NOT_READY;
}

/**
 * @brief 检查 DATA_IN/OUT 的 buffer/长度/段表是否落在请求数据窗口内
 *
 * `nand_cmd_req_s` 不带 buffer 容量；这里用 PAGE_BUFFER_SIZE 作上限。
 * 实际分配由 fc_nand_dispatch 的 req_* 构建层保证，本检查拦住 UOP 表改错
 * 造成的 operand 越界和长度溢出。
 *
 * @param request 命令请求
 * @param uop     DATA_IN/OUT 微指令（operand = buffer 偏移）
 * @return true = 范围合法；false = buffer 为空、长度为 0 或越界
 */
static BOOL nand_fmc_data_range_is_valid(const nand_fmc_cfg_s *config, const nand_cmd_req_s *request, const nand_uop_s *uop)
{
    /* 几何来自板级配置；与器件拓扑不一致时 release 也拒绝，不越界搬数据。 */
    if ((config->cw_size == 0U) || (config->page_size != (config->cw_size * CW_NUM)) || (config->plane_count == 0U) || (config->plane_count > PLANE_NUM))
    {
        return false;
    }

    if (request->data_length == 0U)
    {
        return false;
    }

    const DWORD buffer_size = config->page_size * config->plane_count;

    if (uop->operand > buffer_size)
    {
        return false;
    }
    if ((DWORD)request->data_length > (buffer_size - uop->operand))
    {
        return false;
    }

    if (request->segs != NULL)
    {
        const BOOL has_segs = (request->seg_count > 0U);
        const BOOL within   = (request->seg_count <= NAND_DATA_SEG_MAX);
        const BOOL seg_ok   = has_segs && within;

        return seg_ok;
    }

    const BOOL has_buffer = (request->buffer != NULL);

    return has_buffer;
}

/**
 * @brief 把 request 的数据段裁剪到当前 DATA_IN/OUT UOP 的字节窗口
 *
 * request->segs 覆盖整个命令（单 plane 4 段 / 双 plane 8 段）；UOP operand 是
 * 本 UOP 在 request 内的字节偏移（0 或 PAGE_SIZE）。buffer 路径退化为单段。
 *
 * @param request 命令请求
 * @param uop     DATA_IN/OUT 微指令（operand = 字节偏移）
 * @param out     输出段表（最多 NAND_DATA_SEG_MAX）
 * @param out_count 输出段数
 * @return OK / INVALID_ARGUMENT（段覆盖不足、越界或段数超限）
 */
static nand_result_e nand_fmc_data_segs_collect(const nand_cmd_req_s *request, const nand_uop_s *uop, nand_data_seg_s out[], BYTE *out_count)
{
    ASSERT(request != NULL);
    ASSERT(uop != NULL);
    ASSERT(out != NULL);
    ASSERT(out_count != NULL);

    const DWORD start = uop->operand;
    const DWORD end   = start + (DWORD)request->data_length;

    if (end < start)
    {
        return NAND_RESULT_INVALID_ARGUMENT;
    }

    if (request->segs == NULL)
    {
        if (request->buffer == NULL)
        {
            return NAND_RESULT_INVALID_ARGUMENT;
        }
        out[0].buf = request->buffer + start;
        out[0].len = request->data_length;
        *out_count = 1U;
        return NAND_RESULT_OK;
    }

    DWORD pos = 0U;
    BYTE  n   = 0U;

    for (BYTE i = 0U; i < request->seg_count; i++)
    {
        const nand_data_seg_s *seg = &request->segs[i];

        ASSERT(seg->buf != NULL);
        ASSERT(seg->len > 0U);

        if ((pos + seg->len) <= start)
        {
            pos += seg->len;
            continue;
        }
        if (pos >= end)
        {
            break;
        }

        const DWORD s = (start > pos) ? (start - pos) : 0U;
        const DWORD e = ((end - pos) < seg->len) ? (end - pos) : seg->len;

        if (e <= s)
        {
            break;
        }
        if (n >= NAND_DATA_SEG_MAX)
        {
            return NAND_RESULT_INVALID_ARGUMENT;
        }

        out[n].buf = seg->buf + s;
        out[n].len = e - s;
        n++;
        pos += seg->len;

        if (pos >= end)
        {
            break;
        }
    }

    if ((n == 0U) || (pos < end))
    {
        return NAND_RESULT_INVALID_ARGUMENT;
    }

    *out_count = n;
    return NAND_RESULT_OK;
}

/**
 * @brief 写命令字节（COMMAND）
 *
 * @param uop operand 即命令字节
 * @return 恒 NAND_RESULT_OK
 */
static nand_result_e nand_fmc_exec_command(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(request);
    SSD_DISCARD(timing);
    SSD_DISCARD(completion);
    nand_fmc_write_window(config->command, (BYTE)uop->operand);
    return NAND_RESULT_OK;
}

/**
 * @brief 写列地址低字节（COLUMN_0）
 *
 * ONFI 5 地址周期：列地址 2 字节，本微指令写低字节。
 *
 * @return 恒 NAND_RESULT_OK
 */
static nand_result_e nand_fmc_exec_column_0(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(uop);
    SSD_DISCARD(timing);
    SSD_DISCARD(completion);

    const BYTE address_byte = nand_fmc_address_byte(request->column);
    nand_fmc_write_window(config->address, address_byte);
    return NAND_RESULT_OK;
}

/**
 * @brief 写列地址高字节（COLUMN_1）
 *
 * @return 恒 NAND_RESULT_OK
 */
static nand_result_e nand_fmc_exec_column_1(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(uop);
    SSD_DISCARD(timing);
    SSD_DISCARD(completion);

    const BYTE address_byte = nand_fmc_address_byte(request->column >> 8U);
    nand_fmc_write_window(config->address, address_byte);
    return NAND_RESULT_OK;
}

/**
 * @brief 写行地址低字节（ROW_0）
 *
 * @param uop operand 作 row[] 的 plane 下标（multi-plane 时两个 plane 分两段写）
 * @return 恒 NAND_RESULT_OK
 */
static nand_result_e nand_fmc_exec_row_0(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(timing);
    SSD_DISCARD(completion);

    BYTE       address_byte = 0U;
    const BOOL row_ok       = nand_fmc_row_byte(request, uop, 0U, &address_byte);
    ASSERT_REJECT(row_ok, NAND_RESULT_INVALID_ARGUMENT, "ROW_0: plane out of range");
    nand_fmc_write_window(config->address, address_byte);
    return NAND_RESULT_OK;
}

/**
 * @brief 写行地址中间字节（ROW_1，第 8~15 位）
 *
 * @param uop operand 作 row[] 的 plane 下标
 * @return 恒 NAND_RESULT_OK
 */
static nand_result_e nand_fmc_exec_row_1(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(timing);
    SSD_DISCARD(completion);

    BYTE       address_byte = 0U;
    const BOOL row_ok       = nand_fmc_row_byte(request, uop, 8U, &address_byte);
    ASSERT_REJECT(row_ok, NAND_RESULT_INVALID_ARGUMENT, "ROW_1: plane out of range");
    nand_fmc_write_window(config->address, address_byte);
    return NAND_RESULT_OK;
}

/**
 * @brief 写行地址高字节（ROW_2，第 16~23 位）
 *
 * @param uop operand 作 row[] 的 plane 下标
 * @return 恒 NAND_RESULT_OK
 */
static nand_result_e nand_fmc_exec_row_2(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(timing);
    SSD_DISCARD(completion);

    BYTE       address_byte = 0U;
    const BOOL row_ok       = nand_fmc_row_byte(request, uop, 16U, &address_byte);
    ASSERT_REJECT(row_ok, NAND_RESULT_INVALID_ARGUMENT, "ROW_2: plane out of range");
    nand_fmc_write_window(config->address, address_byte);
    return NAND_RESULT_OK;
}

/**
 * @brief 向 NAND 写数据（DATA_IN）
 *
 * 经 nand_data_ops 把 buffer 搬到 FMC 数据窗口；PIO/MDMA 由后端决定。
 *
 * @param uop operand 作 buffer 偏移（multi-plane program 第二 plane）
 * @return NAND_RESULT_OK；数据阶段失败时返回后端错误码（TIMEOUT / OPERATION_FAILED）
 * @note 上下文：仅主循环
 */
static nand_result_e nand_fmc_exec_data_in(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(timing);

    /* 请求由 fc_nand_dispatch.c 的 req_* 构建，DATA_IN/OUT 必带缓冲或段表；
     * UOP 表改错时 release 也要拒绝，不能越界读写数据段。 */
    const BOOL data_range_ok = nand_fmc_data_range_is_valid(config, request, uop);
    ASSERT_REJECT(data_range_ok, NAND_RESULT_INVALID_ARGUMENT, "DATA_IN: buffer/length out of range");

    nand_data_seg_s     data_segs[NAND_DATA_SEG_MAX];
    BYTE                data_seg_count = 0U;
    const nand_result_e seg_st         = nand_fmc_data_segs_collect(request, uop, data_segs, &data_seg_count);

    ASSERT_REJECT(seg_st == NAND_RESULT_OK, seg_st, "DATA_IN: segment coverage");

    const nand_result_e st = nand_fmc_data_step(config, xfer, NAND_DATA_DIR_MEM_TO_FMC, data_segs, data_seg_count, request->data_length);

    if (st == NAND_RESULT_NOT_READY)
    {
        return st; /* 让出：引擎保持 uop_index，下轮继续 */
    }
    if (st != NAND_RESULT_OK)
    {
        completion->execution_status = st;
        return st;
    }

    completion->execution_status = NAND_RESULT_OK;
    return NAND_RESULT_OK;
}

/**
 * @brief 从 NAND 读数据（DATA_OUT）
 *
 * 与 DATA_IN 对称，经 nand_data_ops 从 FMC 数据窗口读入缓冲。
 *
 * @param uop operand 作 buffer 偏移（multi-plane read 第二 plane）
 * @return NAND_RESULT_OK；数据阶段失败时返回后端错误码（TIMEOUT / OPERATION_FAILED）
 * @note 上下文：仅主循环
 */
static nand_result_e nand_fmc_exec_data_out(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;

    SSD_DISCARD(timing);

    /* 请求由 fc_nand_dispatch.c 的 req_* 构建，DATA_IN/OUT 必带缓冲或段表；
     * UOP 表改错时 release 也要拒绝，不能越界读写数据段。 */
    const BOOL data_range_ok = nand_fmc_data_range_is_valid(config, request, uop);
    ASSERT_REJECT(data_range_ok, NAND_RESULT_INVALID_ARGUMENT, "DATA_OUT: buffer/length out of range");

    nand_data_seg_s     data_segs[NAND_DATA_SEG_MAX];
    BYTE                data_seg_count = 0U;
    const nand_result_e seg_st         = nand_fmc_data_segs_collect(request, uop, data_segs, &data_seg_count);

    ASSERT_REJECT(seg_st == NAND_RESULT_OK, seg_st, "DATA_OUT: segment coverage");

    const nand_result_e st = nand_fmc_data_step(config, xfer, NAND_DATA_DIR_FMC_TO_MEM, data_segs, data_seg_count, request->data_length);

    if (st == NAND_RESULT_NOT_READY)
    {
        return st; /* 让出：引擎保持 uop_index，下轮继续 */
    }
    if (st != NAND_RESULT_OK)
    {
        completion->execution_status = st;
        return st;
    }

    if (request->operation == OP_READ_ID)
    {
        /* READ_ID 固定回 5 字节；短缓冲不打印，避免 debug 日志越界。 */
        ASSERT_REJECT(request->data_length >= 5U, NAND_RESULT_INVALID_ARGUMENT, "READ_ID: data_length < 5");
        /* DEBUG 档，默认 INFO 档不打印。 */
        LOGD(LOG_TAG_NAND "READ_ID data=%02hhX %02hhX %02hhX %02hhX %02hhX buffer=%p\r\n", request->buffer[0], request->buffer[1], request->buffer[2], request->buffer[3], request->buffer[4], (void *)request->buffer);
    }

    completion->execution_status = NAND_RESULT_OK;
    return NAND_RESULT_OK;
}

/**
 * @brief 读 70h 状态字节（DATA_OUT_STATUS）
 *
 * 直读 DQ 总线写入 completion->nand_status，不经 buffer。
 *
 * @return 恒 NAND_RESULT_OK
 */
static nand_result_e nand_fmc_exec_data_out_status(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    const nand_fmc_cfg_s *config = (const nand_fmc_cfg_s *)context;
    BYTE                  status;

    SSD_DISCARD(uop);
    SSD_DISCARD(timing);
    SSD_DISCARD(request);
    /* 直读 DQ 总线 → completion->nand_status（状态值通过 completion 链→CQ，不写 buffer） */
    status                  = *config->data;
    completion->nand_status = status;

    return NAND_RESULT_OK;
}

/**
 * @brief 检查 nand_status 的 FAIL 位（CHECK_FAIL）
 *
 * 只查 bit0 FAIL；READY 由 WAIT_READY / JUMP_IF_NOT_READY 保证。
 *
 * @return NAND_RESULT_OK / NAND_RESULT_OPERATION_FAILED
 */
static nand_result_e nand_fmc_exec_check_fail(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    SSD_DISCARD(context);
    SSD_DISCARD(uop);
    SSD_DISCARD(request);
    SSD_DISCARD(timing);
    const nand_result_e result = ((completion->nand_status & NAND_STATUS_FAIL) == 0U) ? NAND_RESULT_OK : NAND_RESULT_OPERATION_FAILED;

    return result;
}

/**
 * @brief cache program 状态检查：FAIL 与上一页 FAILC 同查（CHECK_FAIL_CACHE）
 *
 * 只查 FAIL 会把中间页失败当成功，末页 10h 再确认映射 = 静默坏数据。
 * 批次首页（OP_TWO_PLANE_PROGRAM_CACHE_FIRST / OP_PROGRAM_PAGE_CACHE_FIRST）
 * 无本批上一页，FAILC 可能是上一批残留，故只查 FAIL。
 *
 * @return NAND_RESULT_OK / NAND_RESULT_OPERATION_FAILED
 */
static nand_result_e nand_fmc_exec_check_fail_cache(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    SSD_DISCARD(context);
    SSD_DISCARD(uop);
    SSD_DISCARD(timing);

    /* 批次首页之前没有本批的 cache 页：FAILC 可能残留上一批结果，只查 FAIL。
     * 其余 cache 页必须同时查 FAILC（上一页 cache program 的成败）。 */
    const BYTE bad = ((request->operation == OP_TWO_PLANE_PROGRAM_CACHE_FIRST) || (request->operation == OP_PROGRAM_PAGE_CACHE_FIRST)) ? NAND_STATUS_FAIL : NAND_STATUS_FAIL | NAND_STATUS_FAILC;

    const nand_result_e result = ((completion->nand_status & bad) == 0U) ? NAND_RESULT_OK : NAND_RESULT_OPERATION_FAILED;

    return result;
}

/**
 * @brief 按当前 op 的 timing 表执行固定微秒延时
 *
 * `operand` 是 `nand_timing_field_e`，不是微秒数；实际值来自
 * `g_nand_operation_map[request->operation].timing`，由引擎把该表的指针传入。
 *
 * @param uop operand = NAND_TIMING_TWB / TWH / TADL
 * @param timing 当前操作的时序表
 * @return NAND_RESULT_OK / NAND_RESULT_INVALID_ARGUMENT（字段越界或值为 0）
 */
static nand_result_e nand_fmc_exec_delay_timing(void *context, nand_data_xfer_s *xfer, const nand_uop_s *uop, const nand_cmd_req_s *request, const nand_op_timing_s *timing, nand_cmd_comp_s *completion)
{
    SSD_DISCARD(xfer);
    WORD delay_us_value;

    SSD_DISCARD(context);
    SSD_DISCARD(request);
    SSD_DISCARD(completion);

    ASSERT(timing != NULL);
    ASSERT(uop->operand < NAND_TIMING_FIELD_COUNT);

    switch ((nand_timing_field_e)uop->operand)
    {
        case NAND_TIMING_TWB:
            delay_us_value = timing->twb_us;
            break;
        case NAND_TIMING_TWHR:
            delay_us_value = timing->twhr_us;
            break;
        case NAND_TIMING_TADL:
            delay_us_value = timing->tadl_us;
            break;
        default:
            ASSERT_DEFAULT(nand_timing_field_e);
            return NAND_RESULT_INVALID_ARGUMENT;
    }

    ASSERT_REJECT(delay_us_value != 0U,
                  NAND_RESULT_INVALID_ARGUMENT,
                  "delay timing: field=%lu value=0",
                  uop->operand);
    delay_us(delay_us_value);
    return NAND_RESULT_OK;
}

/**
 * @brief 取指定 target 的 FMC 后端
 *
 * 同步路径与 fc_nand_dispatch_task_load() 都按 (ch,ce) 取后端。
 *
 * @return 后端接口（handlers 为 const 表，context 指向该 target 的 config）
 */
/* --------------------------------------------------------------------
 * g_nand_fmc_handlers — UOP → handler 调度表
 *   说明与注意事项见文件开头的前向声明处。
 * -------------------------------------------------------------------- */
static const nand_uop_handler_fn_t g_nand_fmc_handlers[NAND_UOP_COUNT] = {
    [NAND_UOP_WAIT_READY]        = nand_fmc_exec_wait_ready,
    [NAND_UOP_COMMAND]           = nand_fmc_exec_command,
    [NAND_UOP_COLUMN_0]          = nand_fmc_exec_column_0,
    [NAND_UOP_COLUMN_1]          = nand_fmc_exec_column_1,
    [NAND_UOP_ROW_0]             = nand_fmc_exec_row_0,
    [NAND_UOP_ROW_1]             = nand_fmc_exec_row_1,
    [NAND_UOP_ROW_2]             = nand_fmc_exec_row_2,
    [NAND_UOP_DATA_IN]           = nand_fmc_exec_data_in,
    [NAND_UOP_DATA_OUT]          = nand_fmc_exec_data_out,
    [NAND_UOP_DATA_OUT_STATUS]   = nand_fmc_exec_data_out_status,
    [NAND_UOP_JUMP_IF_NOT_READY] = NULL,
    [NAND_UOP_CHECK_FAIL]        = nand_fmc_exec_check_fail,
    [NAND_UOP_CHECK_FAIL_CACHE]  = nand_fmc_exec_check_fail_cache,
    [NAND_UOP_DELAY_TIMING]      = nand_fmc_exec_delay_timing,
};

const nand_phy_backend_s *nand_phy_backend_get(BYTE ch, BYTE ce)
{
    ASSERT((ch < CH_NUM) && (ce < CE_NUM));
    return &g_nand_fmc_instances[ch][ce].backend;
}

/**
 * @brief 装配指定 target 的 FMC 后端
 *
 * @param ch/ce 目标坐标
 * @param config FMC 窗口指针 + R/B# 接线（按值复制进实例）
 * @return NAND_RESULT_OK；MDMA 通道池初始化失败或构建未编 MDMA 后端时
 *         NAND_RESULT_OPERATION_FAILED
 * @note 前置：config 已填 FMC 窗口 / 几何 / 超时；MDMA 通道由平台池动态申请
 * @note 上下文：仅主循环
 */

nand_result_e nand_fmc_init_target(BYTE ch, BYTE ce, const nand_fmc_cfg_s *config)
{
    /* 前置条件由调用者保证（板级/器件初始化传入 const config） */
    ASSERT(config != NULL);
    ASSERT((ch < CH_NUM) && (ce < CE_NUM));

    if ((dma_nand_set_window(config->data) != FUNC_STATUS_SUCCESS) || (dma_nand_pool_init() != FUNC_STATUS_SUCCESS))
    {
        return NAND_RESULT_OPERATION_FAILED;
    }

    LOGI(LOG_TAG_NAND "data path=MDMA bus=%hhu\r\n", config->bus);

    g_nand_fmc_instances[ch][ce].config           = *config;
    g_nand_fmc_instances[ch][ce].backend.handlers = g_nand_fmc_handlers;
    g_nand_fmc_instances[ch][ce].backend.context  = &g_nand_fmc_instances[ch][ce].config; /* 指向实例内持久副本 */
    /* data_ctx 在 init 时绑定；页数据传输动态申请 MDMA 通道。 */
    g_nand_fmc_instances[ch][ce].config.data_ctx  = nand_fmc_dma_ctx_get(ch, ce);
    return NAND_RESULT_OK;
}
