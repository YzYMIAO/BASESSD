#ifndef SSD_HOST_IO_H
#define SSD_HOST_IO_H

#include "ssd_request.h"
#include "ssd_types.h"

/*
 * host_io — HIL host 请求表 + 跨前端受理上下文。
 *
 * 本模块合并了原来的两件事，因为它们是同一个生命周期：
 *   · 固定 tag 表：entry 存储、tag/owner/used 计数；
 *   · 受理上下文：entry 分配/归还、跨前端 host mutex；submit 由前端直接调 controller。
 *
 * 表项 alloc/free 内联在 begin/end；mutex try_acquire/release 只对 CLI `wp`
 * 直连 FTL 的例外公开。前端通过 begin / end 使用，不直接碰 entry 表；submit
 * 由前端直接调 controller。
 *
 * 不负责：SCSI / CLI 解析、TinyUSB 事件重放、写背压策略、FTL 语义。
 * 写背压由 USB 前端在 submit 前调用 `ssd_controller_write_is_admitted()`；
 * CLI `wp` 直连 FTL，不经过本模块。
 *
 * 生命周期：
 *   begin → 前端填 request → controller submit → 前端等完成 → end
 * 同一前端可重复 begin（entry / mutex 已持有则幂等）；end 可重复调用。
 *
 * 不变量：entry 是 request 的唯一来源。entry != NULL 时 request 必为
 * `&entry->request`；前端只在 begin 成功后的派发 / 完成路径访问 request。
 * WAIT_MUTEX 期间可能仍在等 entry（表满），此时不得访问 request。
 */

/* 表项上界 = 3 个 USB 槽（2 数据 + 1 控制）+ 1 条 CLI pending。
 * usb_msc.c 有 _Static_assert 保证槽数增加时这里同步扩容。 */
#define SSD_HOST_ENTRY_NUM (4U)

typedef enum SSD_HOST_OWNER_E
{
    SSD_HOST_OWNER_NONE = 0, /* 无前端占用 */
    SSD_HOST_OWNER_USB,      /* USB MSC 前端 */
    SSD_HOST_OWNER_CLI,      /* UART CLI 前端 */
    SSD_HOST_OWNER_COUNT     /* 枚举上界（不是合法 owner） */
} ssd_host_owner_e;

typedef struct SSD_HOST_ENTRY_S
{
    BOOL      in_use;  /* true = 该 entry 已分配 */
    BYTE      tag;     /* == 数组下标（唯一） */
    BYTE      owner;   /* ssd_host_owner_e */
    ssd_req_s request; /* 已解析主机请求（由分配者按 H47 填充） */
} ssd_host_entry_s;

typedef struct SSD_HOST_REQ_TABLE_S
{
    ssd_host_entry_s entries[SSD_HOST_ENTRY_NUM]; /* 固定 tag 表：下标即 tag */
    BYTE             used;                        /* 当前占用数 */

    /* 跨前端在飞互斥锁（唯一来源）：NONE = 没有主机命令占用。
     * 同一前端可有多条在飞（USB 两个写 chunk / CLI wp 多组），用计数；
     * 另一前端必须等计数归零后才能占用。 */
    ssd_host_owner_e mutex_owner;      /* 当前占用互斥锁的前端 */
    BYTE             mutex_hold_count; /* 该前端的在飞占用数 */
} ssd_host_req_table_s;

typedef struct SSD_HOST_IO_S
{
    ssd_ctl_s        *ctl;        /* 所属 controller（entry / mutex 的账本） */
    ssd_host_entry_s *entry;      /* 已分配 entry；NULL = 未占用；request = &entry->request */
    ssd_host_owner_e  owner;      /* 占用前端 */
    BOOL              mutex_held; /* true = 已占用 host mutex */
} ssd_host_io_s;

/**
 * @brief 初始化 host 请求表（清零 entry / used / mutex 账本）。
 *
 * @param table 请求表（非空）
 *
 * @note 表由 controller 持有存储，但**只有本模块**维护它的不变量；controller
 *       初始化时也必须经本入口，不得直接 memset 表内部字段。
 */
void ssd_host_io_table_init(ssd_host_req_table_s *table);

/**
 * @brief 分配 entry 并尝试占用 host mutex（同一前端可重复调用）。
 *
 * @param io    上下文（首次使用前需清零）
 * @param ctl   Controller 上下文（非空）
 * @param owner 前端（USB / CLI；NONE 非法）
 * @return SSD_STATUS_OK    entry 与 mutex 均就绪
 *         SSD_STATUS_BUSY  请求表满 / 另一前端持有 mutex；可保留上下文下一轮重试
 *         （entry 可能已分配、mutex 未取得；调用者放弃时用 ssd_host_io_end 归还）
 */
ssd_status_e ssd_host_io_begin(ssd_host_io_s *io, ssd_ctl_s *ctl, ssd_host_owner_e owner);

/**
 * @brief 归还 entry 并释放 host mutex（幂等；可在 begin 失败后调用）。
 *
 * @param io 上下文
 */
void ssd_host_io_end(ssd_host_io_s *io);

/**
 * @brief 只占 host mutex、不分配 entry（CLI `wp` 直连 FTL 的例外）。
 *
 * 普通前端走 begin/end + controller submit；本 API 只给不建 host request 的
 * 直连路径，保证它与 controller 路径共用同一把跨前端锁。
 *
 * @param table 请求表
 * @param owner 前端（只允许 CLI）
 * @return true = 已占用；false = 另一前端持有
 */
BOOL ssd_host_io_mutex_try_acquire(ssd_host_req_table_s *table, ssd_host_owner_e owner);

/**
 * @brief 释放 host mutex（与 try_acquire 配对；CLI `wp` 例外）。
 *
 * @param table 请求表
 * @param owner 必须与当前 mutex_owner 一致
 */
void ssd_host_io_mutex_release(ssd_host_req_table_s *table, ssd_host_owner_e owner);

#endif /* SSD_HOST_IO_H */
