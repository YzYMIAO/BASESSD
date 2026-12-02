#ifndef SSD_HOST_IO_H
#define SSD_HOST_IO_H

#include "controller.h"
#include "host_req_table.h"

/*
 * host_io — 前端无关的 host 请求受理上下文（entry + host mutex）。
 *
 * 职责：唯一拥有 entry 分配/归还、跨前端 host mutex 的 acquire/release；
 * 前端只负责协议解析、请求字段填充、缓冲与读流式状态。
 *
 * 不负责：SCSI / CLI 解析、TinyUSB 事件重放、写准入策略、FTL 语义。
 * 写准入仍由 USB 前端在 submit 前调用 `ssd_controller_host_write_admit()`；
 * CLI `wp` 直连 FTL，不经过本模块。
 *
 * 生命周期：
 *   begin → 前端填 request → submit → 前端等完成 → end
 * 同一前端可重复 begin（entry / mutex 已持有则幂等）；end 可重复调用。
 */

typedef struct SSD_HOST_IO_S
{
    ssd_ctl_s        *ctl;        /* 所属 controller（entry / mutex 的账本） */
    ssd_host_entry_s *entry;      /* 已分配 entry；NULL = 未占用 */
    ssd_req_s        *req;        /* = &entry->request；entry 为 NULL 时也为 NULL */
    ssd_host_owner_e  owner;      /* 占用前端 */
    BOOL              mutex_held; /* true = 已占用 host mutex */
} ssd_host_io_s;

/**
 * @brief 分配 entry 并尝试占用 host mutex（同一前端可重复调用）。
 *
 * @param io    上下文（首次使用前需清零）
 * @param ctl   Controller 上下文
 * @param owner 前端（USB / CLI；NONE 非法）
 * @return SSD_STATUS_OK    entry 与 mutex 均就绪
 *         SSD_STATUS_BUSY  请求表满 / 另一前端持有 mutex；可保留上下文下一轮重试
 *         （entry 可能已分配、mutex 未取得；调用者放弃时用 ssd_host_io_end 归还）
 */
ssd_status_e ssd_host_io_begin(ssd_host_io_s *io, ssd_ctl_s *ctl, ssd_host_owner_e owner);

/**
 * @brief 把已填好的 request 提交给 controller（调用前必须 begin 成功）。
 *
 * @param io 上下文
 * @return controller 返回码；mutex 未持有 / entry 为空时返回 SSD_STATUS_BUSY
 */
ssd_status_e ssd_host_io_submit(ssd_host_io_s *io);

/**
 * @brief 归还 entry 并释放 host mutex（幂等；可在 begin 失败后调用）。
 *
 * @param io 上下文
 */
void ssd_host_io_end(ssd_host_io_s *io);

/**
 * @brief 上下文是否持有 entry。
 *
 * @param io 上下文
 * @return true = 已分配 entry
 */
BOOL ssd_host_io_active(const ssd_host_io_s *io);

/**
 * @brief 取上下文的 request（entry 为空时返回 NULL）。
 *
 * @param io 上下文
 * @return request 指针
 */
ssd_req_s *ssd_host_io_request(ssd_host_io_s *io);

#endif /* SSD_HOST_IO_H */
