/*
 * host_req_table.c — HIL host 请求表（固定 tag 表 + 跨前端 mutex，见 host_req_table.h）
 *
 * 这不是 NVMe SQ/CQ 的软件模型：BOT 串行下没有 doorbell/多队列。它只负责
 * 「请求归属 + tag 分配 + 单一生命周期」，让 USB MSC 和 UART CLI 共用同一张表。
 * 接 NVMe 时在本模块上扩展环形队列/完成队列。
 */

#include "host_req_table.h"

#include "assertion.h"

#include <string.h>

/**
 * @brief 占用计数 +1（调用者已确认 allows / 同 owner）
 *
 * @param table 请求表
 * @param owner 前端
 */
static void ssd_host_mutex_take(ssd_host_req_table_s *table, ssd_host_owner_e owner)
{
    ASSERT(table->mutex_hold_count < 0xFFU);

    if (table->mutex_owner == SSD_HOST_OWNER_NONE)
    {
        table->mutex_owner = owner;
    }
    table->mutex_hold_count++;
}

/**
 * @brief 当前前端能否占用 host mutex（NONE 或 owner 自己持有）。
 *
 * @param table 请求表
 * @param owner 前端（USB / CLI；NONE 非法）
 * @return true = 可占用；false = 另一前端持有
 */
BOOL ssd_host_mutex_can_acquire(const ssd_host_req_table_s *table, ssd_host_owner_e owner)
{
    ASSERT(table != NULL);
    ASSERT((owner > SSD_HOST_OWNER_NONE) && (owner < SSD_HOST_OWNER_COUNT));

    return (table->mutex_owner == SSD_HOST_OWNER_NONE) || (table->mutex_owner == owner);
}

/**
 * @brief 是否有任一前端占用了 host mutex。
 *
 * @param table 请求表
 * @return true = 有主机命令在飞
 */
BOOL ssd_host_mutex_is_held(const ssd_host_req_table_s *table)
{
    ASSERT(table != NULL);

    return (table->mutex_owner != SSD_HOST_OWNER_NONE) ? true : false;
}

/**
 * @brief 占用 host mutex（同一前端可重复占用，计数递增）。
 *
 * @param table 请求表
 * @param owner 前端（USB / CLI）
 * @return true = 已占用；false = 另一前端持有
 */
BOOL ssd_host_mutex_try_acquire(ssd_host_req_table_s *table, ssd_host_owner_e owner)
{
    if (ssd_host_mutex_can_acquire(table, owner) == false)
    {
        return false;
    }

    ssd_host_mutex_take(table, owner);
    return true;
}

/**
 * @brief 释放 host mutex（与 acquire 一一配对）。
 *
 * @param table 请求表
 * @param owner 必须与当前 mutex_owner 一致
 */
void ssd_host_mutex_release(ssd_host_req_table_s *table, ssd_host_owner_e owner)
{
    ASSERT(table != NULL);
    ASSERT(table->mutex_hold_count > 0U);
    /* 错主释放会静默改写 mutex 会计：release 档也必须拒绝（判据 9），
     * 因此这里用 ASSERT_REJECT_VOID 而非仅 debug 的 ASSERT。 */
    ASSERT_REJECT_VOID(table->mutex_owner == owner, "host mutex owner mismatch on release\r\n");

    table->mutex_hold_count--;
    if (table->mutex_hold_count == 0U)
    {
        table->mutex_owner = SSD_HOST_OWNER_NONE;
    }
}

/**
 * @brief 清零整张请求表。
 *
 * @param table 请求表（由 ssd_ctl_s 持有）
 */
void ssd_host_req_table_init(ssd_host_req_table_s *table)
{
    ASSERT(table != NULL);
    memset(table, 0, sizeof(*table));
}

/**
 * @brief 取一个空闲 entry（tag = 数组下标）。
 *
 * request 字段不清零——调用者按 H47 先 memset / 逐字段赋值。
 *
 * @param table 请求表
 * @param owner 占用前端（USB / CLI；NONE 非法）
 * @return 空闲 entry；表满返回 NULL
 */
ssd_host_entry_s *ssd_host_req_table_alloc(ssd_host_req_table_s *table, ssd_host_owner_e owner)
{
    ASSERT(table != NULL);
    ASSERT((owner > SSD_HOST_OWNER_NONE) && (owner < SSD_HOST_OWNER_COUNT));

    for (BYTE i = 0U; i < SSD_HOST_ENTRY_NUM; i++)
    {
        ssd_host_entry_s *entry = &table->entries[i];

        if (entry->in_use == false)
        {
            entry->in_use = true;
            entry->tag    = i;
            entry->owner  = (BYTE)owner;
            table->used++;
            return entry;
        }
    }

    return NULL;
}

/**
 * @brief 归还一个已分配的 entry，并清零其 request。
 *
 * @param table 请求表
 * @param entry 必须是 in_use 的 entry
 */
void ssd_host_req_table_free(ssd_host_req_table_s *table, ssd_host_entry_s *entry)
{
    ASSERT(table != NULL);
    ASSERT(entry != NULL);
    ASSERT(entry->in_use == true);
    ASSERT(table->used > 0U);

    memset(entry, 0, sizeof(*entry));
    table->used--;
}
