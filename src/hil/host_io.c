/*
 * host_io.c — 前端无关的 host 请求受理上下文（entry + host mutex）
 *
 * 只有本模块改 host 请求表的 used / mutex_owner / mutex_hold_count。前端不再各自
 * 组合「分配 entry → acquire mutex → controller submit」；漏一步就会 mutex 永久
 * 被占用 或 entry 泄漏，且不报错。
 */

#include "host_io.h"

#include "assertion.h"

/**
 * @brief 分配 entry 并尝试占用 host mutex（同一前端可重复调用）。
 *
 * @param io    上下文（首次使用前需清零）
 * @param ctl   Controller 上下文
 * @param owner 前端（USB / CLI；NONE 非法）
 * @return SSD_STATUS_OK    entry 与 mutex 均就绪
 *         SSD_STATUS_BUSY  请求表满 / 另一前端持有 mutex
 *         SSD_STATUS_INVALID_ARGUMENT entry 已属于另一 controller / 前端
 */
ssd_status_e ssd_host_io_begin(ssd_host_io_s *io, ssd_ctl_s *ctl, ssd_host_owner_e owner)
{
    ASSERT(io != NULL);
    ASSERT(ctl != NULL);
    ASSERT((owner > SSD_HOST_OWNER_NONE) && (owner < SSD_HOST_OWNER_COUNT));

    if (io->entry == NULL)
    {
        io->entry = ssd_host_req_table_alloc(&ctl->host_req_table, owner);

        if (io->entry == NULL)
        {
            return SSD_STATUS_BUSY; /* 请求表满 */
        }

        io->req   = &io->entry->request;
        io->ctl   = ctl;
        io->owner = owner;
    }
    else
    {
        ASSERT(io->ctl == ctl);
        ASSERT(io->owner == owner);

        if ((io->ctl != ctl) || (io->owner != owner))
        {
            return SSD_STATUS_INVALID_ARGUMENT;
        }
    }

    if (io->mutex_held == false)
    {
        if (ssd_host_mutex_try_acquire(&ctl->host_req_table, owner) == false)
        {
            return SSD_STATUS_BUSY; /* 另一前端持有 mutex */
        }
        io->mutex_held = true;
    }

    return SSD_STATUS_OK;
}

/**
 * @brief 把已填好的 request 提交给 controller（调用前必须 begin 成功）。
 *
 * @param io 上下文
 * @return controller 返回码；mutex 未持有 / entry 为空时返回 SSD_STATUS_BUSY
 */
ssd_status_e ssd_host_io_submit(ssd_host_io_s *io)
{
    ASSERT(io != NULL);

    if ((io->entry == NULL) || (io->mutex_held == false))
    {
        return SSD_STATUS_BUSY;
    }

    ASSERT(io->req == &io->entry->request);

    return ssd_controller_submit(io->ctl, io->req);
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
        ASSERT(io->ctl != NULL);

        if (io->ctl != NULL)
        {
            ssd_host_req_table_free(&io->ctl->host_req_table, io->entry);
        }
        io->entry = NULL;
        io->req   = NULL;
    }

    if (io->mutex_held != false)
    {
        ASSERT(io->ctl != NULL);

        if (io->ctl != NULL)
        {
            ssd_host_mutex_release(&io->ctl->host_req_table, io->owner);
        }
        io->mutex_held = false;
    }

    io->ctl = NULL;
}

/**
 * @brief 上下文是否持有 entry。
 *
 * @param io 上下文
 * @return true = 已分配 entry
 */
BOOL ssd_host_io_active(const ssd_host_io_s *io)
{
    ASSERT(io != NULL);

    const BOOL active = (io->entry != NULL) ? true : false;

    return active;
}

/**
 * @brief 取上下文的 request（entry 为空时返回 NULL）。
 *
 * @param io 上下文
 * @return request 指针
 */
ssd_req_s *ssd_host_io_request(ssd_host_io_s *io)
{
    ASSERT(io != NULL);

    return io->req;
}
