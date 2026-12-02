#ifndef SSD_HOST_REQ_TABLE_H
#define SSD_HOST_REQ_TABLE_H

#include "ssd_request.h"
#include "ssd_types.h"

#include <stdbool.h>

/*
 * HIL host 请求表（固定 tag 表 + 跨前端 host mutex）。
 *
 * **不是命令队列**：没有 head/tail、没有 doorbell、没有 SQ/CQ 环形。BOT 串行下
 * 主机一次只发一条命令，但设备内部仍可能有多条 host request 在飞（USB 写 chunk
 * lookahead / 控制槽 / CLI pending）。本模块为这些请求统一分配 entry、记录归属与
 * tag，并保证 USB MSC 与 UART CLI 不同时向 controller / FTL 提交。
 *
 * 映射（概念对应 NVMe，形态按 BOT 简化）：
 *   host entry (tag = 下标)  ≈ SQ slot / 命令 tag
 *   entry->request           ≈ 已解析的主机请求
 *   request.complete_flag    ≈ CQ 条目（前端轮询，usb_msc_task / cli poll）
 *   host mutex                ≈ 本仓自拟的跨前端互斥（mutex-like）；主流用多队列 +
 *                               硬件仲裁，但仲裁是并发选择，不是同一机制
 *
 * 接 NVMe 时在本模块上扩展环形队列 / 完成队列，不要把 usb_msc 的槽状态再复制一份。
 */

/* 表项上界 = 3 个 USB 槽（2 数据 + 1 控制）+ 1 条 CLI pending。
 * USB 槽可先占 entry 再等 host mutex；CLI 同一时刻最多一条在飞请求。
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
     * 另一前端必须等计数归零后才能占用。前端提交与释放只走
     * ssd_host_mutex_try_acquire / _release，各 handler 不再自查对方状态。 */
    ssd_host_owner_e mutex_owner;      /* 当前占用互斥锁的前端 */
    BYTE             mutex_hold_count; /* 该前端的在飞占用数 */
} ssd_host_req_table_s;

/**
 * @brief 当前前端能否占用 host mutex（NONE 或 owner 自己持有）。
 *
 * @param table 请求表
 * @param owner 前端（USB / CLI；NONE 非法）
 * @return true = 可占用；false = 另一前端持有
 */
BOOL ssd_host_mutex_can_acquire(const ssd_host_req_table_s *table, ssd_host_owner_e owner);

/**
 * @brief 是否有任一前端占用了 host mutex。
 *
 * @param table 请求表
 * @return true = 有主机命令在飞（含等待提交的 USB 槽）
 */
BOOL ssd_host_mutex_is_held(const ssd_host_req_table_s *table);

/**
 * @brief 清零整张请求表（含 mutex）。
 *
 * @param table 请求表（由 ssd_ctl_s 持有）
 */
void ssd_host_req_table_init(ssd_host_req_table_s *table);

/**
 * @brief 取一个空闲 entry（tag = 数组下标）。
 *
 * request 字段不清零——调用者按 H47 先 memset / 逐字段赋值。
 *
 * @param table 请求表
 * @param owner 占用前端（USB / CLI；NONE 非法）
 * @return 空闲 entry；表满返回 NULL
 */
ssd_host_entry_s *ssd_host_req_table_alloc(ssd_host_req_table_s *table, ssd_host_owner_e owner);

/**
 * @brief 归还一个已分配的 entry，并清零其 request。
 *
 * @param table 请求表
 * @param entry 必须是 in_use 的 entry
 */
void ssd_host_req_table_free(ssd_host_req_table_s *table, ssd_host_entry_s *entry);

/**
 * @brief 占用 host mutex（同一前端可重复占用，计数递增）。
 *
 * 调用者必须先用 ssd_host_mutex_can_acquire() 确认；抢占另一前端是逻辑错误。
 *
 * @param table 请求表
 * @param owner 前端（USB / CLI）
 * @return true = 已占用；false = 另一前端持有
 */
BOOL ssd_host_mutex_try_acquire(ssd_host_req_table_s *table, ssd_host_owner_e owner);

/**
 * @brief 释放 host mutex（与 acquire 一一配对；计数归零后 owner 回到 NONE）。
 *
 * @param table 请求表
 * @param owner 必须与当前 mutex_owner 一致
 */
void ssd_host_mutex_release(ssd_host_req_table_s *table, ssd_host_owner_e owner);

#endif /* SSD_HOST_REQ_TABLE_H */
