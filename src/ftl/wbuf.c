/*
 * wbuf.c — 页打包写缓冲（page-packing write buffer）
 *
 * 职责：
 *   · 把同一 pair 窗口内的多次 host 写攒成一页，窗口填满 / 切窗口 / 显式 flush /
 *     空闲时一次编程（两 plane 都有数据即一条 multi-plane）；
 *   · 写指针按页推进，消除「逐子操作分配整对页」的浪费。
 *
 * 关键机制：
 *   · 槽位位图 / 占用 / 组位图 / 计数都在 handle 内；flush 失败（背压）不消费本子操作；
 *   · 空闲 flush 是 host 写的确定性收尾，不是后台任务；
 *   · 模块边界：本文件不 include ftl.h，只持 allocator / pending / migrate 三个窄指针。
 *
 * 与其他模块：
 *   · 上游：host_io（APPEND 子操作）、ftl_service（MAYBE_FLUSH_IDLE）、flush/trim（FLUSH/DROP）；
 *   · 下游：allocator（页对）、pending（组子操作）、fc/FTL 异步写、migrate（紧急 GC 端口）。
 */

#include "wbuf.h"

#include "assertion.h"
#include "bit_ops.h"
#include "fc_interface.h"     /* fc_command_alloc / fc_command_release / FC_* 配置常量 */
#include "ftl_fc_interface.h" /* ftl_cmd_* / ftl_plane_* */
#include "ftl_op.h"           /* ftl_op_submit / FTL_OP_HOST_IO */
#include "log.h"
#include "migrate.h"      /* mig_handle_s / mig_gc_request_urgent */
#include "ssd_compiler.h" /* DTCM_DATA */
#include "ssd_types.h"
#include "timer.h" /* platform_now_ms（取不到页对的兜底计时） */

#include <string.h>

/* 文件级变量 */
// 每实例页打包写缓冲：定义与内存域（DTCM，CPU-only 热数据）都归本模块。
// NOLOAD ⇒ 启动不清零，ftl_init 绑定后对该实例显式 memset。
static wb_handle_s s_wbuf[FTL_DIE_MAX] DTCM_DATA;

/* ── init ── */

/**
 * @brief 初始化 wbuf handle
 *
 * 整块清零（窗口 / 占用 / 组位图 / 计数）后绑定 owner 指针；不碰介质。
 *
 * @param h       wbuf handle
 * @param alloc   allocator
 * @param pending pending 表
 * @param migrate migrate handle
 */
void wb_init(wb_handle_s *h, alc_s *alloc, pend_ctx_s *pending, struct MIGRATE_HANDLE_S *migrate)
{
    // 前置条件：ftl_init 调本函数前已由 contract_check_handles 证明各容器非空
    // （alloc / pending 为实例内嵌对象的地址，migrate 由同一审计保证）⇒ 不重复检查。
    memset(h, 0, sizeof(*h));

    for (BYTE slot = 0U; slot < FTL_LBA_PER_PAIR; slot++)
    {
        h->buf[slot] = FC_BUF_ID_INVALID;
    }

    h->alloc   = alloc;
    h->pending = pending;
    h->migrate = migrate;
}

/**
 * @brief 从 FC buffer 池申请一个 CW buffer（CRIT 额度）
 *
 * @return buffer ID；池空返回 FC_BUF_ID_INVALID（调用者按 FTL_AGAIN 处理）
 */
static fc_buf_id_t wb_buf_alloc(void)
{
    const fc_cmd_class_e saved = ftl_cmd_class_set(FC_CMD_CLASS_CRIT);
    const fc_buf_id_t    id    = fc_buffer_alloc();

    SSD_DISCARD(ftl_cmd_class_set(saved));
    return id;
}

/* ── lba ── */

/**
 * @brief 该 LBA 在 flat CW 位图（occupied / 命令 cw_bitmap）里的位。
 *
 * ⚠ 走 ftl_cw_bit 而非手写 `1U << ftl_lba_pair_slot(lba)`——两者逐值同构
 * （slot ≡ plane*CW_NUM + cw），而 ftl_cw_bit 已文档化为**所有** CW 位图的唯一构造器
 * （见 ftl_config.h）。ftl_lba_pair_slot 仍用于 data[] 的**数组下标**（不是位）。
 *
 * @param lba 逻辑地址
 * @return 位掩码（bit = plane*CW_NUM + cw）
 */
static BYTE wb_lba_bit(DWORD lba)
{
    return ftl_cw_bit(ftl_lba_plane(lba), ftl_lba_cw(lba));
}

/* ── workspace ── */

/**
 * @brief 取本实例的页打包写缓冲工作区（定义在 wbuf.c，DTCM）
 *
 * @param die 紧凑 die 号（< FTL_DIE_MAX）
 * @return 本实例句柄（非空）
 */
wb_handle_s *wb_workspace_get(BYTE die)
{
    ASSERT(die < FTL_DIE_MAX);
    return &s_wbuf[die];
}

/* ── has ── */

/**
 * @brief 查询该 LBA 在当前窗口的缓冲槽是否有数据
 *
 * @param h   wbuf handle
 * @param lba 全局 host LBA
 * @return true = 命中，可从缓冲直接读；false = 未命中 / 窗口未开
 */
BOOL wb_has_lba(const wb_handle_s *h, DWORD lba)
{
    if (h->open == false)
    {
        return false;
    }
    if (ftl_lba_pair_base(lba) != h->base)
    {
        return false;
    }

    return (h->occupied & wb_lba_bit(lba)) != 0U;
}

BOOL wb_has_lba_any(DWORD lba)
{
    for (BYTE die = 0U; die < DIE_MAX; die++)
    {
        const wb_handle_s *h = wb_workspace_get(die);

        if ((h != NULL) && wb_has_lba(h, lba))
        {
            return true;
        }
    }

    return false;
}

/* ── read ── */

/**
 * @brief 从缓冲拷出 1 IU
 *
 * 未命中不写 out；拷出后缓冲仍保持占用。
 *
 * @param h   wbuf handle
 * @param lba 全局 host LBA
 * @param out 输出 IU（调用者保证非 NULL）
 * @return true = 命中并拷出；false = 未命中（out 未写）
 */
BOOL wb_read(const wb_handle_s *h, DWORD lba, void *out)
{
    if (wb_has_lba(h, lba) == false)
    {
        return false;
    }

    const BYTE  slot = ftl_lba_pair_slot(lba);
    const BYTE *src  = fc_buffer_get_user_data(h->buf[slot]);

    ASSERT(src != NULL);
    memcpy(out, src, FTL_IU_BYTES);
    return true;
}

/* ── flush ── */

/**
 * @brief 把当前缓冲页编程成一条 NAND 写命令并注册 pending。
 * 空缓冲直接返回 FTL_OK；资源不足一律背压，缓冲原样保留（下轮重试）。
 *
 * @param h wbuf handle
 * @return FTL_OK    空缓冲 / 已提交（提交成功即清缓冲）
 *         FTL_AGAIN host 写预算不足 / pending 表满 / 取不到页对（已登记紧急 GC）/
 *                   page0 异步写屏障未满足 / 建链资源（命令 / 描述符 / 缓冲池）不足 / SQ 满
 *         FTL_ERROR 建链失败（入参、地址或命令链错误）
 */
static ftl_status_e wb_flush(wb_handle_s *h)
{
    if ((h->open == false) || (h->occupied == 0U))
    {
        return FTL_OK; /* 空：nothing to do */
    }

    // 资源次序：先查预算与 pending 余量（不占资源），再取页对；命令 / desc 由
    // helper 分配，buffer 已在 APPEND 时持有。页对之后的任何失败都由统一错误出口
    // alc_super_open_rewind_pair 归还（否则页对凭空蒸发，表现为容量无声流失）。
    // host 写给后台留资源：池接近满时先背压，别把 CP/GC/journal 的命令槽吃光。
    // 这里 buffer 只按 page0 padding 额外算；wbuf 已持有的 buffer 已在 buffer_used。
    if (ftl_fc_host_budget_ok_write(0U) == false)
    {
        return FTL_AGAIN;
    }

    if (pend_slot_count(h->pending) >= FTL_PENDING_MAX)
    {
        return FTL_AGAIN;
    }

    // 分配新页（**逐 plane 独立选块**——Policy B）。Free Pool 耗尽 → **背压**：
    // 登记紧急 GC 后返回 FTL_AGAIN，缓冲原样保留，由 ftl_drain_group 下轮重试。
    // ⚠ 搬移是异步 job：在完成回调/写路径里同步等它会把 superloop 卡死。
    DWORD pba[PLANE_NUM];

    const ftl_status_e alc_st = alc_super_open_alloc_pair(h->alloc, ALC_SUPER_ALLOC_HOT, pba);

    if (alc_st != FTL_OK)
    {
        if (alc_st != FTL_AGAIN)
        {
            return alc_st;
        }

        if (h->migrate != NULL)
        {
            mig_gc_request_urgent(h->migrate);
        }

        const DWORD now_ms = platform_now_ms();

        if (now_ms != 0U)
        {
            if (h->alloc_fail_ms == 0U)
            {
                h->alloc_fail_ms = now_ms;
            }
            else if ((now_ms - h->alloc_fail_ms) > WBUF_ALLOC_STALL_TIMEOUT_MS)
            {
                h->alloc_fail_ms = 0U;
                LOGE(LOG_TAG_FTL "wbuf: no block for %lums — fail host write (free=%hu)\r\n", WBUF_ALLOC_STALL_TIMEOUT_MS, h->alloc->free_count);
                return FTL_ERROR;
            }
        }
        return alc_st;
    }

    h->alloc_fail_ms = 0U; /* 取到页对：清兜底计时 */

    // page0 异步写屏障：page>0 的写必须等同一 plane 的 page0 成功完成。
    for (BYTE p = 0U; p < PLANE_NUM; p++)
    {
        if (bit_mask_any(h->occupied, ftl_cw_plane_mask(p)) && (pba_to_page(pba[p]) > 0U) && (alc_super_open_pba_state(h->alloc, FTL_TEMP_HOT, pba[p]) != ALC_SUPER_PBA_OPEN_PAGE0_DONE))
        {
            alc_super_open_rewind_pair(h->alloc, FTL_TEMP_HOT);
            return FTL_AGAIN;
        }
    }

    const BYTE nplanes = ftl_cw_bitmap_plane_count(h->occupied);
    const BYTE n_cw    = ftl_cw_bitmap_popcount(h->occupied);
    BOOL       page0   = false;

    for (BYTE p = 0U; p < PLANE_NUM; p++)
    {
        if (pba_to_page(pba[p]) == 0U)
        {
            page0 = true;
            break;
        }
    }

    DWORD write_bitmap = h->occupied;
    BYTE  write_planes = nplanes;
    BYTE  pad_slots[FTL_LBA_PER_PAIR];
    BYTE  pad_count = 0U;

    if (page0)
    {
        // page0 补全：**缺失的 CW 全部补零**（不只是缺失的 plane——半满 plane 的
        // 其余 CW 同样在 full-pair 位图里），命令按 full pair 写，保证两个 plane 的
        // page0 都非空白（page0 异步写屏障 / full rebuild 的 page0 捷径前提）。
        // 映射仍只按原 occupied 位图确认，补出的 CW 不指向任何 LBA。
        // padding 的 CW 也要有自己的 FC buffer（desc 不能共享 buffer），flush 时现场申请。
        for (BYTE slot = 0U; slot < CW_TOTAL_MAX; slot++)
        {
            if (bit_mask_any(h->occupied, BIT(slot)) == false)
            {
                pad_slots[pad_count++] = slot;
            }
        }
        write_bitmap = FTL_CACHE_FULL_CW;
        write_planes = PLANE_NUM;
    }

    if (ftl_fc_host_budget_ok_write(pad_count) == false)
    {
        alc_super_open_rewind_pair(h->alloc, FTL_TEMP_HOT);
        return FTL_AGAIN;
    }

    fc_buf_id_t pad_ids[FTL_LBA_PER_PAIR];
    BYTE        pad_allocated = 0U;

    for (BYTE i = 0U; i < pad_count; i++)
    {
        const fc_buf_id_t id = wb_buf_alloc();

        if (id == FC_BUF_ID_INVALID)
        {
            for (BYTE j = 0U; j < pad_allocated; j++)
            {
                fc_buffer_release(pad_ids[j]);
            }
            alc_super_open_rewind_pair(h->alloc, FTL_TEMP_HOT);
            return FTL_AGAIN;
        }

        memset(fc_buffer_get_user_data(id), 0, FTL_IU_BYTES);
        pad_ids[pad_allocated++] = id;
    }

    fc_buf_id_t write_buf[CW_TOTAL_MAX];

    for (BYTE slot = 0U; slot < CW_TOTAL_MAX; slot++)
    {
        write_buf[slot] = FC_BUF_ID_INVALID;
        if (bit_mask_any(h->occupied, BIT(slot)))
        {
            write_buf[slot] = h->buf[slot];
        }
    }
    for (BYTE i = 0U; i < pad_allocated; i++)
    {
        write_buf[pad_slots[i]] = pad_ids[i];
    }

    const ftl_page_cfg_s *cfg = FTL_PAGE_CFG_DATA(ftl_lba_page(h->base));
    fc_cmd_s             *cmd = NULL;

    ftl_pair_write_s write;

    write.out_cmd   = &cmd;
    write.pba       = pba;
    write.cw_bitmap = write_bitmap;
    write.operation = ftl_plane_write_op(write_planes);
    write.cfg       = cfg;

    ftl_status_e ret = ftl_async_write_pair_cmd_with_buffers(&write, write_buf);

    if (ret != FTL_OK)
    {
        goto wbuf_flush_fail; /* helper 已 keep-buffers 回滚；wbuf 持有的 buffer 不变 */
    }

    // 注册 pending（owners = 贡献本页的组位掩码；lba = 窗口基址；buffer 传 NULL：
    // 数据已由命令的 desc 链持有，pending 不再引用页镜像）。
    pend_req_s *pending = pend_alloc(h->pending, ftl_cmd_id(cmd));

    if (pending == NULL)
    {
        ret = FTL_AGAIN; /* pending 表满：瞬态 */
        goto wbuf_flush_fail;
    }

    pending->owners     = h->owners;
    pending->op         = page0 ? PENDING_OP_WRITE_PAGE0 : PENDING_OP_WRITE;
    pending->n_cw       = n_cw;
    pending->cw_bitmap  = h->occupied;
    pending->lba        = h->base;
    pending->buffer     = NULL;
    pending->cache_role = PEND_CACHE_ROLE_NONE;

    ftl_pba_plane_copy(pending->new_pba, pba);

    pend_validate(pending);

    // 提交（tag = HOST_IO ⇒ 完成时由 g_op_callbacks[FTL_OP_HOST_IO] 收尾）。
    // ctx 传 NULL：host I/O 的私有状态在 pending 表里（比 request 表更全）。
    if (ftl_op_submit(cmd, FTL_OP_HOST_IO, NULL) != FTL_OK)
    {
        const WORD cmd_id = ftl_cmd_id(cmd);

        pend_remove(h->pending, cmd_id); /* 先摘 pending */
        ret = FTL_AGAIN;                 /* SQ 满：瞬态（缓冲保留，下次重试） */
        goto wbuf_flush_fail;
    }

    // 观测口：一页一次编程；lba/n_cw/planes/pba 即"合并到哪、写了哪"的判据。
    // status/ms 不在这里：本行是提交点，完成结果由 cache-wr / 组完成路径负责。
    // ⚠ 只在 TRACE 输出：批量写下每 4 KB 一行，比 NAND 编程慢一个量级。
#if defined(DEBUG)
    const DWORD pba1 = (write_planes > 1U) ? pba[1] : UINT32_MAX;

    LOGT(LOG_TAG_FTL "wbuf flush lba=%lu n_cw=%hhu planes=%hhu pba0=%08lx pba1=%08lx owners=0x%08lx\r\n", h->base, n_cw, write_planes, pba[0], pba1, h->owners);
#endif

    // 提交成功：buffer 归命令，wbuf 清 ID；FC 在完成时释放。
    for (BYTE slot = 0U; slot < FTL_LBA_PER_PAIR; slot++)
    {
        h->buf[slot] = FC_BUF_ID_INVALID;
    }
    h->open     = false;
    h->occupied = 0U;
    h->owners   = 0U;
    h->base     = 0U;
    h->flushed_pages++;

    return FTL_OK;

// 统一错误出口（H8 允许的唯一 goto）：回滚命令槽但**保留 wbuf 已持有的 buffer**，
// 归还 padding buffer 与页对。页对尚未编程（命令从未提交）⇒ 归还是安全的；
// 缓冲原样保留 ⇒ 下轮重试。
wbuf_flush_fail:
    if (cmd != NULL)
    {
        fc_command_release_keep_buffers(cmd->cmd_id);
    }
    for (BYTE i = 0U; i < pad_allocated; i++)
    {
        fc_buffer_release(pad_ids[i]);
    }
    alc_super_open_rewind_pair(h->alloc, FTL_TEMP_HOT);
    return ret;
}

/* ── append ── */

/**
 * @brief 把一个组的 n 个 CW 攒进当前窗口；窗口切换时先编程旧页。
 *
 * @param h      wbuf handle
 * @param gi     贡献组号（登记进 owners / pending 子操作计数）
 * @param lba    起始 LBA（n 个连续 LBA）
 * @param buffer 数据源（n × FTL_IU_BYTES）
 * @param n      CW 数
 * @return FTL_OK    已攒入（满页立即编程失败也返回 OK，留给 idle flush 重试）
 *         FTL_AGAIN 换窗口时旧页 flush 背压，本子操作未消费，需重试
 */
static ftl_status_e wb_append(wb_handle_s *h, WORD gi, DWORD lba, const void *buffer, BYTE n)
{
    const DWORD window = ftl_lba_pair_base(lba);

    // 换窗口：先把旧窗口编程掉。flush 失败（背压）则本子操作不消费，下轮重试。
    if ((h->open) && (h->base != window))
    {
        ftl_status_e st = wb_flush(h);

        if (st != FTL_OK)
        {
            return st;
        }
    }

    // 新窗口先记窗口基址，**不置 open**：buffer 申请失败时本子操作未消费，
    // 必须保持「无打开窗口」，否则 open && occupied==0 会让 idle flush 永远无事可做。
    if (h->open == false)
    {
        h->base     = window;
        h->occupied = 0U;
        h->owners   = 0U;
    }

    ASSERT((n > 0U) && (n <= FTL_LBA_PER_PAIR));

    /* 先把本批需要的新 buffer 全部申请好：任何一次失败都不改 h 状态，
     * 新申请的 ID 直接归还；本批未消费，host 组下轮重试。 */
    BYTE        new_slots[FTL_LBA_PER_PAIR];
    fc_buf_id_t new_ids[FTL_LBA_PER_PAIR];
    BYTE        new_count = 0U;

    for (BYTE k = 0U; k < n; k++)
    {
        const BYTE slot = ftl_lba_pair_slot(lba + k);
        BOOL       seen = false;

        for (BYTE j = 0U; j < new_count; j++)
        {
            if (new_slots[j] == slot)
            {
                seen = true;
                break;
            }
        }
        if ((seen == true) || (h->buf[slot] != FC_BUF_ID_INVALID))
        {
            continue;
        }

        const fc_buf_id_t id = wb_buf_alloc();

        if (id == FC_BUF_ID_INVALID)
        {
            for (BYTE j = 0U; j < new_count; j++)
            {
                fc_buffer_release(new_ids[j]);
            }
            return FTL_AGAIN;
        }

        new_slots[new_count] = slot;
        new_ids[new_count]   = id;
        new_count++;
    }

    for (BYTE j = 0U; j < new_count; j++)
    {
        h->buf[new_slots[j]] = new_ids[j];
    }

    h->open = true;

    const BYTE *src = (const BYTE *)buffer;

    for (BYTE k = 0U; k < n; k++)
    {
        const BYTE slot = ftl_lba_pair_slot(lba + k);
        BYTE      *dst  = fc_buffer_get_user_data(h->buf[slot]);

        ASSERT(dst != NULL);
        memcpy(dst, src + (k * FTL_IU_BYTES), FTL_IU_BYTES);
        h->occupied |= wb_lba_bit(lba + k);
    }
    h->owners |= ftl_group_bit(gi);
    pend_group_add_subop(h->pending, gi);

    // 满：尝试立即编程（失败则留给 idle flush 重试；append 本身已成功 ⇒ 仍返 OK，
    // 否则调用者会重发同一子操作 ⇒ 重复计数）。
    if (h->occupied == FTL_CACHE_FULL_CW)
    {
        SSD_DISCARD(wb_flush(h));
    }

    return FTL_OK;
}

/* ── drop ── */

/**
 * @brief 从缓冲丢弃一个 LBA（TRIM）；窗口被清空时结算全部贡献组的在飞数。
 *
 * @param h   wbuf handle
 * @param lba 逻辑地址
 * @return true = 命中并已丢弃
 *         false = 不在缓冲（无打开窗口 / pair 窗口不同 / 槽位为空）
 */
static BOOL wb_drop(wb_handle_s *h, DWORD lba)
{
    if (wb_has_lba(h, lba) == false)
    {
        return false;
    }

    const BYTE slot = ftl_lba_pair_slot(lba);

    if (h->buf[slot] != FC_BUF_ID_INVALID)
    {
        fc_buffer_release(h->buf[slot]);
        h->buf[slot] = FC_BUF_ID_INVALID;
    }

    h->occupied &= ~wb_lba_bit(lba);
    h->drop_count++;

    if (h->occupied == 0U)
    {
        // 窗口被清空：本页不再编程，退掉贡献者的 append（它们从未真正写盘）。
        // 每个贡献组对该窗口至多一次 append ⇒ 逐组递减一次即在飞数配平。
        // ⚠ 本动作是 wbuf 的**内部不变量**（occupied 清空 ⟺ owners 必须结算），
        // 收在这里，不由调用者手工维护（CLAUDE.md §3.1）。
        pend_group_subop_finish_multi(h->pending, h->owners, SSD_STATUS_OK);
        h->open   = false;
        h->owners = 0U;
        h->base   = 0U;
    }

    return true;
}

/* ── reset ── */

/**
 * @brief 丢弃整页缓冲，并按写失败（IO_ERROR）结算 owners 的在飞数。
 *
 * @param h wbuf handle
 */
static void wb_reset(wb_handle_s *h)
{
    for (BYTE slot = 0U; slot < FTL_LBA_PER_PAIR; slot++)
    {
        if (h->buf[slot] != FC_BUF_ID_INVALID)
        {
            fc_buffer_release(h->buf[slot]);
            h->buf[slot] = FC_BUF_ID_INVALID;
        }
    }

    if (h->owners != 0U)
    {
        // 缓冲里的写被整体丢弃（介质已擦净）⇒ 按**写失败**收尾。不能只清零 owners：
        // 那些组仍在等子操作完成，直接丢会让它们的在飞数永不归零、host 写挂死。
        pend_group_subop_finish_multi(h->pending, h->owners, SSD_STATUS_IO_ERROR);
    }

    h->open     = false;
    h->occupied = 0U;
    h->owners   = 0U;
    h->base     = 0U;
}

/* ── idle ── */

/**
 * @brief 无打开窗口或仍有写组会 append 本窗口时不动；否则尝试编程。
 *
 * @param h wbuf handle
 * @return FTL_OK 无需编程或已提交；其余同 wb_flush（失败时缓冲原样保留，
 *         错误由 wb_handle 锁存 ⇒ host FLUSH 可快速失败，不等墙钟超时）
 */
static ftl_status_e wb_idle_flush(wb_handle_s *h)
{
    if (h->open == false)
    {
        return FTL_OK;
    }

    if (pend_group_has_window_pending(h->pending, h->base))
    {
        return FTL_OK; /* 还有写组会把数据 append 进本窗口 → 先别 flush */
    }

    return wb_flush(h);
}

/* ── status ── */

/**
 * @brief 用 handle 当前状态填写上报结构。
 *
 * @param h   wbuf handle
 * @param out 出参：状态上报（调用者保证非 NULL）
 */
static void wb_status_fill(const wb_handle_s *h, wb_status_s *out)
{
    out->base.critical  = false; /* wbuf 是 host 写路径的一部分，由 host 补发步驱动 */
    out->base.wants_run = h->open || (h->occupied != 0U);
    out->base.progress  = h->flushed_pages;
    out->base.next_ms   = 0U;
    out->base.error     = h->error;

    /* 硬失败不作为独立状态：flush 是 best-effort，失败由 `base.error` 与
     * 上层的 deferred error 表达；下一次成功的 FLUSH/RESET 自然清除。 */
    if (h->open)
    {
        out->state      = WBUF_STATE_OPEN;
        out->base.state = FTL_MODULE_RUNNING;
    }
    else
    {
        out->state      = WBUF_STATE_IDLE;
        out->base.state = FTL_MODULE_IDLE;
    }

    out->open          = h->open;
    out->occupied      = h->occupied;
    out->owners        = h->owners;
    out->flushed_pages = h->flushed_pages;
    out->drop_count    = h->drop_count;
}

/* ── handle ── */

/**
 * @brief wbuf typed 入口：按 trigger->kind 分发
 *
 * 只做分发，不承载事件逻辑。错误锁存：任一 kind 返回 FTL_ERROR 即置位；
 * 只有成功的 FLUSH / MAYBE_FLUSH_IDLE / RESET 清除（APPEND / DROP 的成功不代表
 * 写路径恢复），经 `wb_status_s.base.error` 上报。不设独立失败状态：FLUSH 继续
 * 尝试把窗口推下去，由 flush 自身的超时兜底。
 *
 * @param h       wbuf handle
 * @param trigger 触发描述
 * @param out     可选状态上报（可为 NULL）
 * @return 各 kind 的返回语义见 wbuf.h
 */
ftl_status_e wb_handle(wb_handle_s *h, const wb_trigger_s *trigger, wb_status_s *out)
{
    ftl_status_e st = FTL_OK;

    switch (trigger->kind)
    {
        case WBUF_TRIGGER_APPEND:
            st = wb_append(h, trigger->gi, trigger->lba, trigger->data, trigger->n);
            break;

        case WBUF_TRIGGER_FLUSH:
            st = wb_flush(h);
            break;

        case WBUF_TRIGGER_DROP:
            SSD_DISCARD(wb_drop(h, trigger->lba));
            break;

        case WBUF_TRIGGER_RESET:
            wb_reset(h);
            break;

        case WBUF_TRIGGER_MAYBE_FLUSH_IDLE:
            st = wb_idle_flush(h);
            break;

        default:
            st = FTL_ERROR;
            break;
    }

    if (st == FTL_ERROR)
    {
        h->error = FTL_ERROR;
    }
    else if ((st == FTL_OK) && ((trigger->kind == WBUF_TRIGGER_FLUSH) || (trigger->kind == WBUF_TRIGGER_MAYBE_FLUSH_IDLE) || (trigger->kind == WBUF_TRIGGER_RESET)))
    {
        h->error = FTL_OK;
    }

    if (out != NULL)
    {
        wb_status_fill(h, out);
    }
    return st;
}
