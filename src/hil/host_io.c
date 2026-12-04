/*
 * host_io.c — HIL host 请求表 + 跨前端受理上下文
 *
 * 只有本模块改请求表的 used / mutex_owner / mutex_hold_count。前端只通过
 * begin/end 使用；submit 由前端直接调 controller；表项 alloc/free 内联在 begin/end。
 * 漏一步就是 mutex 永久被占用或 entry 泄漏，且不报错。
 */

#include "host_io.h"

#include "assertion.h"
#include "controller.h"

#include <string.h>

void ssd_host_io_table_init(ssd_host_req_table_s *table)
{
    ASSERT(table != NULL);
    memset(table, 0, sizeof(*table));
}

/**
 * @brief 尝试占用 host mutex（同一前端可重复占用，计数递增）。
 *
 * @param table 请求表
 * @param owner 前端（USB / CLI）
 * @return true = 已占用；false = 另一前端持有
 */
BOOL ssd_host_io_mutex_try_acquire(ssd_host_req_table_s *table, ssd_host_owner_e owner)
{
    ASSERT(table != NULL);
    ASSERT((owner > SSD_HOST_OWNER_NONE) && (owner < SSD_HOST_OWNER_COUNT));

    if ((table->mutex_owner != SSD_HOST_OWNER_NONE) && (table->mutex_owner != owner))
    {
        return false;
    }

    ASSERT(table->mutex_hold_count < 0xFFU);
    if (table->mutex_owner == SSD_HOST_OWNER_NONE)
    {
        table->mutex_owner = owner;
    }
    table->mutex_hold_count++;
    return true;
}

/**
 * @brief 释放 host mutex（与 try_acquire 一一配对）。
 *
 * @param table 请求表
 * @param owner 必须与当前 mutex_owner 一致
 */
void ssd_host_io_mutex_release(ssd_host_req_table_s *table, ssd_host_owner_e owner)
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
 * @brief 分配 entry 并尝试占用 host mutex（同一前端可重复调用）。
 *
 * @param io    上下文（首次使用前需清零）
 * @param ctl   Controller 上下文
 * @param owner 前端（USB / CLI；NONE 非法）
 * @return SSD_STATUS_OK    entry 与 mutex 均就绪
 *         SSD_STATUS_BUSY  请求表满 / 另一前端持有 mutex
 */
ssd_status_e ssd_host_io_begin(ssd_host_io_s *io, ssd_ctl_s *ctl, ssd_host_owner_e owner)
{
    ASSERT(io != NULL);
    ASSERT(ctl != NULL);
    ASSERT((owner > SSD_HOST_OWNER_NONE) && (owner < SSD_HOST_OWNER_COUNT));

    if (io->entry == NULL)
    {
        ssd_host_req_table_s *table = &ctl->host_req_table;

        for (BYTE i = 0U; i < SSD_HOST_ENTRY_NUM; i++)
        {
            ssd_host_entry_s *entry = &table->entries[i];

            if (entry->in_use == false)
            {
                entry->in_use = true;
                entry->tag    = i;
                entry->owner  = (BYTE)owner;
                table->used++;
                io->entry = entry;
                break;
            }
        }

        if (io->entry == NULL)
        {
            return SSD_STATUS_BUSY; /* 请求表满 */
        }

        io->ctl   = ctl;
        io->owner = owner;
    }
    else
    {
        /* 同一上下文只能绑一个 controller / 前端；换绑是编程错误。 */
        ASSERT(io->ctl == ctl);
        ASSERT(io->owner == owner);
    }

    if (io->mutex_held == false)
    {
        if (ssd_host_io_mutex_try_acquire(&ctl->host_req_table, owner) == false)
        {
            return SSD_STATUS_BUSY; /* 另一前端持有 mutex */
        }
        io->mutex_held = true;
    }

    return SSD_STATUS_OK;
}

/**
 * @brief 归还 entry 并释放 host mutex（幂等）。
 *
 * @param io 上下文
 */
void ssd_host_io_end(ssd_host_io_s *io)
{
    ASSERT(io != NULL);

    if (io->entry != NULL)
    {
        ssd_host_entry_s *entry = io->entry;

        memset(entry, 0, sizeof(*entry));
        io->ctl->host_req_table.used--;
        io->entry = NULL;
    }

    if (io->mutex_held != false)
    {
        ASSERT(io->ctl != NULL);
        ssd_host_io_mutex_release(&io->ctl->host_req_table, io->owner);
        io->mutex_held = false;
    }

    io->ctl = NULL;
}
