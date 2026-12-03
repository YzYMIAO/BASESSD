/*
 * boot_mbr.c — 空白介质的默认 MBR 补写（boot 专用，同步泵）
 *
 * 职责：读 LBA0，判断是否需要写默认 MBR，并在写后等 Journal/CP 落盘。
 * 不属于 controller 生命周期 / 请求受理；调用点在 boot 的 FTL recover 之后、
 * USB 枚举之前。
 */

#include "boot_mbr.h"

#include "assertion.h"
#include "bit_ops.h"
#include "ftl_interface.h"
#include "log.h"
#include "watchdog.h"

#include <string.h>

/* ── 默认 MBR 布局（IBM PC 分区表，512 B 逻辑扇区）──
 * 偏移与取值来自标准 MBR 结构：分区项 0 从偏移 446 起 16 B，LBA 字段在项内
 * +8/+12，引导签名 0x55AA 位于扇区末尾。 */
#define SSD_MBR_SECTOR_BYTES        512U /* host 逻辑扇区 = 512 B（与 USB_MSC_BLOCK_SIZE 同一口径） */
#define SSD_MBR_PART_ENTRY_OFFSET   446U /* 分区项 0 起始 */
#define SSD_MBR_PART_LBA_OFFSET     454U /* 分区项 0 内：起始 LBA */
#define SSD_MBR_PART_COUNT_OFFSET   458U /* 分区项 0 内：扇区数 */
#define SSD_MBR_SIGNATURE_OFFSET    510U /* 引导签名低字节 */
#define SSD_MBR_SIGNATURE_LO        0x55U
#define SSD_MBR_SIGNATURE_HI        0xAAU
#define SSD_MBR_PART_TYPE_FAT32_LBA 0x0CU    /* 分区类型：FAT32 LBA */
#define SSD_MBR_FIRST_PARTITION_LBA 128U     /* 64 KiB 对齐，与 usb_verify.ps1 的布局一致 */
#define SSD_MBR_SERVICE_SPIN_MAX    1000000U /* 同步等待上界：轮数由 NAND 最坏延迟决定 */

/**
 * @brief 小端写 32 bit（MBR 字段）
 *
 * @param p 目标
 * @param v 值
 */
static void mbr_put32(BYTE *p, DWORD v)
{
    put_unaligned_le32(v, p);
}

/**
 * @brief 推进一轮 NAND 完成与目标 LUN 后端的 host 补发
 *
 * MBR 的同步读/写不能只调 `ftl_service_pump()`：未映射 LBA 的首次读会起
 * L2P region 异步加载，组停在 `next=0`，必须由 `ftl_service()` 的 host 补发
 * 重新下发；漏掉它会让 MBR 读/写永远等不到完成。
 *
 * @param ftl 目标 LUN 后端
 */
static void ssd_mbr_service_step(ftl_ctx_s *ftl)
{
    storage_wdg_kick();
    ftl_service_pump();
    ftl_service(ftl);
}

/**
 * @brief LBA0 是否为 format 后未映射的全零扇区
 *
 * FTL 对未映射 LBA 的读取契约是零填充，因此 format 后 LBA0 必然全 0x00。
 * 全 0xFF 不视为空白：那可能是用户实际写入的数据，不能覆盖。
 *
 * @param sector 512 B 扇区
 * @return true  全 0x00；false 有非零字节
 */
static BOOL ssd_lba0_zero(const BYTE sector[SSD_MBR_SECTOR_BYTES])
{
    DWORD zeros = 0U;

    for (DWORD i = 0U; i < SSD_MBR_SECTOR_BYTES; i++)
    {
        zeros += (sector[i] == 0x00U) ? 1U : 0U;
    }

    const BOOL blank = (zeros == SSD_MBR_SECTOR_BYTES);

    return blank;
}

/**
 * @brief 写默认 MBR（分区从 LBA 128 起，类型 0x0C）
 *
 * @param controller Controller 上下文（READY）
 * @return SSD_STATUS_OK；容量不足 / 写 / flush 失败返回错误
 */
static ssd_status_e ssd_mbr_write_default(const ssd_ctl_s *controller)
{
    const DWORD start_lba = SSD_MBR_FIRST_PARTITION_LBA;
    const DWORD max       = ssd_controller_host_lba_max(controller);

    /* controller / READY / ftl[0] 已由唯一调用者 ensure 校验；这里只守容量前提。 */
    if (max <= start_lba)
    {
        return SSD_STATUS_INVALID_ARGUMENT;
    }

    ftl_ctx_s *ftl = ftl_ctx_get(0U);
    BYTE       mbr[SSD_MBR_SECTOR_BYTES];

    memset(mbr, 0, sizeof(mbr));

    /* 分区项 0：LBA 模式；CHS 对现代 Windows 不参与寻址。 */
    mbr[SSD_MBR_PART_ENTRY_OFFSET]      = 0x00U; /* 非活动分区 */
    mbr[SSD_MBR_PART_ENTRY_OFFSET + 1U] = 0x02U; /* start CHS: head */
    mbr[SSD_MBR_PART_ENTRY_OFFSET + 2U] = 0x03U; /* start CHS: sector */
    mbr[SSD_MBR_PART_ENTRY_OFFSET + 3U] = 0x00U; /* start CHS: cylinder */
    mbr[SSD_MBR_PART_ENTRY_OFFSET + 4U] = SSD_MBR_PART_TYPE_FAT32_LBA;
    mbr[SSD_MBR_PART_ENTRY_OFFSET + 5U] = 0xFEU; /* end CHS 占位（LBA 模式） */
    mbr[SSD_MBR_PART_ENTRY_OFFSET + 6U] = 0xFFU;
    mbr[SSD_MBR_PART_ENTRY_OFFSET + 7U] = 0xFFU;
    mbr_put32(&mbr[SSD_MBR_PART_LBA_OFFSET], start_lba);
    mbr_put32(&mbr[SSD_MBR_PART_COUNT_OFFSET], max - start_lba);
    mbr[SSD_MBR_SIGNATURE_OFFSET]      = SSD_MBR_SIGNATURE_LO;
    mbr[SSD_MBR_SIGNATURE_OFFSET + 1U] = SSD_MBR_SIGNATURE_HI;

    volatile BYTE         done   = 0U;
    volatile ssd_status_e status = SSD_STATUS_IO_ERROR;
    ftl_io_req_s          req;

    memset(&req, 0, sizeof(req));
    req.lba           = 0U;
    req.buffer        = mbr;
    req.count         = 1U;
    req.complete_flag = &done;
    req.status_out    = &status;

    if (ftl_submit_write(&req) != FTL_OK)
    {
        return SSD_STATUS_IO_ERROR;
    }

    for (DWORD spin = 0U; (spin < SSD_MBR_SERVICE_SPIN_MAX) && (done == 0U); spin++)
    {
        ssd_mbr_service_step(ftl);
    }

    if ((done == 0U) || (status != SSD_STATUS_OK))
    {
        return SSD_STATUS_IO_ERROR;
    }

    /* MBR 映射必须随 Journal/CP 落盘后才能断电；否则 L2P 回滚回 partitionless。 */
    ftl_flush_begin(ftl);

    for (DWORD spin = 0U; spin < SSD_MBR_SERVICE_SPIN_MAX; spin++)
    {
        ssd_mbr_service_step(ftl);

        if (ftl_flush_step(ftl) != false)
        {
            return SSD_STATUS_OK;
        }
    }

    return SSD_STATUS_IO_ERROR;
}

/**
 * @brief boot 后确保空白介质带默认 MBR
 *
 * @param controller Controller 上下文
 * @return SSD_STATUS_OK / INVALID_ARGUMENT / IO_ERROR
 */
ssd_status_e ssd_boot_mbr_ensure(const ssd_ctl_s *controller)
{
    if ((controller == NULL) || (controller->state != SSD_CONTROLLER_READY))
    {
        return SSD_STATUS_INVALID_ARGUMENT;
    }

    ftl_ctx_s *ftl = ftl_ctx_get(0U);

    if (ftl == NULL)
    {
        return SSD_STATUS_INVALID_ARGUMENT;
    }
    BYTE sector[SSD_MBR_SECTOR_BYTES];

    memset(sector, 0, sizeof(sector));

    volatile BYTE         done   = 0U;
    volatile ssd_status_e status = SSD_STATUS_IO_ERROR;
    ftl_io_req_s          req;

    memset(&req, 0, sizeof(req));
    req.lba           = 0U;
    req.buffer        = sector;
    req.count         = 1U;
    req.complete_flag = &done;
    req.status_out    = &status;

    if (ftl_submit_read(&req) != FTL_OK)
    {
        LOGE("[HIL ] default MBR: LBA0 read submit failed\r\n");
        return SSD_STATUS_IO_ERROR;
    }

    for (DWORD spin = 0U; (spin < SSD_MBR_SERVICE_SPIN_MAX) && (done == 0U); spin++)
    {
        ssd_mbr_service_step(ftl);
    }

    if ((done == 0U) || (status != SSD_STATUS_OK))
    {
        LOGE("[HIL ] default MBR: LBA0 read failed\r\n");
        return SSD_STATUS_IO_ERROR;
    }

    if ((sector[SSD_MBR_SIGNATURE_OFFSET] == SSD_MBR_SIGNATURE_LO) && (sector[SSD_MBR_SIGNATURE_OFFSET + 1U] == SSD_MBR_SIGNATURE_HI))
    {
        return SSD_STATUS_OK; /* 已有 MBR / 文件系统引导扇区，不覆盖 */
    }

    if (ssd_lba0_zero(sector) == false)
    {
        /* LBA0 有数据但不是 MBR：可能是用户自建的分区方案，保持原样。 */
        LOGW("[HIL ] default MBR: LBA0 has data without 55AA; leave unchanged\r\n");
        return SSD_STATUS_OK;
    }

    if (ssd_mbr_write_default(controller) != SSD_STATUS_OK)
    {
        LOGE("[HIL ] default MBR: write failed\r\n");
        return SSD_STATUS_IO_ERROR;
    }

    LOGI("[HIL ] default MBR written (partition LBA 128)\r\n");
    return SSD_STATUS_OK;
}
