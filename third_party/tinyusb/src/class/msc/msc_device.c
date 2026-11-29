/*
 * SPDX-FileCopyrightText: Copyright (c) 2019 Ha Thach (tinyusb.org)
 * SPDX-License-Identifier: MIT
 *
 * This file is part of the TinyUSB stack.
 */

#include "tusb_option.h"

#if (CFG_TUD_ENABLED && CFG_TUD_MSC)

#include "device/dcd.h"         // for faking dcd_event_xfer_complete
#include "device/usbd.h"
#include "device/usbd_pvt.h"

#include "msc_device.h"

// Level where CFG_TUSB_DEBUG must be at least for this driver is logged
#ifndef CFG_TUD_MSC_LOG_LEVEL
  #define CFG_TUD_MSC_LOG_LEVEL   CFG_TUD_LOG_LEVEL
#endif

#define TU_LOG_DRV(...)   TU_LOG(CFG_TUD_MSC_LOG_LEVEL, __VA_ARGS__)

//--------------------------------------------------------------------+
// Weak stubs: invoked if no strong implementation is available
//--------------------------------------------------------------------+
TU_ATTR_WEAK void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16], uint8_t product_rev[4]) {
  (void) lun; (void) vendor_id; (void) product_id; (void) product_rev;
}
TU_ATTR_WEAK uint32_t tud_msc_inquiry2_cb(uint8_t lun, scsi_inquiry_resp_t *inquiry_resp, uint32_t bufsize) {
  (void) lun; (void) inquiry_resp; (void) bufsize;
  return 0;
}
// 【本仓补丁】MODE SENSE(6) 应用回调：默认 0 = 使用内建空响应。
TU_ATTR_WEAK int32_t tud_msc_mode_sense_cb(uint8_t lun, uint8_t page, uint8_t* buffer, uint16_t bufsize) {
  (void) lun; (void) page; (void) buffer; (void) bufsize;
  return 0;
}

//--------------------------------------------------------------------+
// MACRO CONSTANT TYPEDEF
//--------------------------------------------------------------------+
enum {
  MSC_STAGE_CMD  = 0,
  MSC_STAGE_DATA,
  MSC_STAGE_STATUS,
  MSC_STAGE_STATUS_SENT,
  MSC_STAGE_NEED_RESET,
};

typedef struct {
  TU_ATTR_ALIGNED(4) msc_cbw_t cbw; // 31 bytes
  uint8_t  rhport;

  TU_ATTR_ALIGNED(4) msc_csw_t csw; // 13 bytes
  uint8_t  itf_num;
  uint8_t  ep_in;
  uint8_t  ep_out;

  uint32_t total_len;   // byte to be transferred, can be smaller than total_bytes in cbw
  uint32_t xferred_len; // numbered of bytes transferred so far in the Data Stage

  // Bulk Only Transfer (BOT) Protocol
  uint8_t stage;

  // SCSI Sense Response Data
  uint8_t sense_key;
  uint8_t add_sense_code;
  uint8_t add_sense_qualifier;

  bool pending_io; // pending async IO

  // 【本仓补丁】当前数据 chunk 的应用缓冲（READ10/WRITE10 用）。
  // READ10：get 后由协议栈持有，IN 传输完成后 put；
  // WRITE10：应用回调接受后所有权转给应用，协议栈清空。
  void* io_buf;
  bool  io_buf_class_owned; // true = io_buf 归协议栈；reset 时必须 put
  bool  io_buf_app_ref;     // true = 应用槽持有该缓冲（READ ASYNC / WRITE ASYNC 之后）
  bool  wait_buf;           // true = 因无空闲 chunk buffer 暂停，等应用归还后重试
}mscd_interface_t;

static mscd_interface_t _mscd_itf;

// 【本仓补丁】内部控制缓冲：CBW/CSW、标准 SCSI 响应、UNMAP 参数表。
// 应用提供 chunk 缓冲（CFG_TUD_MSC_APP_XFER_BUF）时它可以远小于 chunk 尺寸；
// 否则仍是 chunk 尺寸（上游单缓冲行为）。
#if defined(CFG_TUD_MSC_APP_XFER_BUF)
  #define MSC_EPBUF_SIZE CFG_TUD_MSC_CTRL_BUFSIZE
#else
  #define MSC_EPBUF_SIZE CFG_TUD_MSC_EP_BUFSIZE
#endif

CFG_TUD_MEM_SECTION static struct {
  TUD_EPBUF_DEF(buf, MSC_EPBUF_SIZE);
} _mscd_epbuf;

// 【本仓补丁】默认实现：应用提供 chunk 缓冲时必须实现；否则用内部 epbuf。
TU_ATTR_WEAK void* tud_msc_xfer_buf_get_cb(uint32_t size) {
#if defined(CFG_TUD_MSC_APP_XFER_BUF)
  (void) size;
  return NULL; // 应用必须提供 ≥size 的 chunk 缓冲
#else
  (void) size;
  return _mscd_epbuf.buf;
#endif
}

TU_ATTR_WEAK void tud_msc_xfer_buf_put_cb(void* buf) {
  (void) buf;
}

TU_VERIFY_STATIC(CFG_TUD_MSC_EP_BUFSIZE >= 64, "CFG_TUD_MSC_EP_BUFSIZE must be at least 64");

//--------------------------------------------------------------------+
// INTERNAL OBJECT & FUNCTION DECLARATION
//--------------------------------------------------------------------+
static int32_t proc_builtin_scsi(uint8_t lun, uint8_t const scsi_cmd[16], uint8_t* buffer, uint32_t bufsize);
static void proc_read10_cmd(mscd_interface_t* p_msc);
static void proc_read_io_data(mscd_interface_t* p_msc, int32_t nbytes);
static void proc_write10_cmd(mscd_interface_t* p_msc);
static void proc_write10_host_data(mscd_interface_t* p_msc, uint32_t xferred_bytes);
static void proc_write_io_data(mscd_interface_t* p_msc, uint32_t xferred_bytes, int32_t nbytes);
static bool proc_stage_status(mscd_interface_t* p_msc);

TU_ATTR_ALWAYS_INLINE static inline bool is_data_in(uint8_t dir) {
  return tu_bit_test(dir, 7);
}

TU_ATTR_ALWAYS_INLINE static inline bool send_csw(mscd_interface_t* p_msc) {
  // Data residue is always = host expect - actual transferred
  uint8_t rhport = p_msc->rhport;
  p_msc->csw.data_residue = p_msc->cbw.total_bytes - p_msc->xferred_len;
  p_msc->stage = MSC_STAGE_STATUS_SENT;
  memcpy(_mscd_epbuf.buf, &p_msc->csw, sizeof(msc_csw_t)); //-V1086
  return usbd_edpt_xfer(rhport, p_msc->ep_in , _mscd_epbuf.buf, sizeof(msc_csw_t), false);
}

TU_ATTR_ALWAYS_INLINE static inline bool prepare_cbw(mscd_interface_t* p_msc) {
  uint8_t rhport = p_msc->rhport;
  p_msc->stage = MSC_STAGE_CMD;
  return usbd_edpt_xfer(rhport, p_msc->ep_out,  _mscd_epbuf.buf, sizeof(msc_cbw_t), false);
}

static void fail_scsi_op(mscd_interface_t* p_msc, uint8_t status) {
  msc_cbw_t const * p_cbw = &p_msc->cbw;
  msc_csw_t       * p_csw = &p_msc->csw;
  uint8_t rhport = p_msc->rhport;

  p_csw->status       = status;
  p_csw->data_residue = p_msc->cbw.total_bytes - p_msc->xferred_len;
  p_msc->stage        = MSC_STAGE_STATUS;

  // failed but sense key is not set: default to Illegal Request
  if (p_msc->sense_key == 0) {
    (void) tud_msc_set_sense(p_cbw->lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
  }

  // If there is data stage and not yet complete, stall it
  if (p_cbw->total_bytes && p_csw->data_residue) {
    if (is_data_in(p_cbw->dir)) {
      usbd_edpt_stall(rhport, p_msc->ep_in);
    } else {
      usbd_edpt_stall(rhport, p_msc->ep_out);
    }
  }
}

TU_ATTR_ALWAYS_INLINE static inline uint32_t rdwr10_get_lba(uint8_t const command[]) {
  // use offsetof to avoid pointer to the odd/unaligned address
  const uint32_t lba = tu_unaligned_read32(command + offsetof(scsi_write10_t, lba));
  return tu_ntohl(lba); // lba is in Big Endian
}

TU_ATTR_ALWAYS_INLINE static inline uint16_t rdwr10_get_blockcount(msc_cbw_t const* cbw) {
  uint16_t const block_count = tu_unaligned_read16(cbw->command + offsetof(scsi_write10_t, block_count));
  return tu_ntohs(block_count);
}

TU_ATTR_ALWAYS_INLINE static inline uint16_t rdwr10_get_blocksize(msc_cbw_t const* cbw) {
  // first extract block count in the command
  uint16_t const block_count = rdwr10_get_blockcount(cbw);
  if (block_count == 0) {
    return 0; // invalid block count
  }
  return (uint16_t) (cbw->total_bytes / block_count);
}

static uint8_t rdwr10_validate_cmd(msc_cbw_t const* cbw) {
  uint8_t status = MSC_CSW_STATUS_PASSED;
  uint16_t const block_count = rdwr10_get_blockcount(cbw);

  if (cbw->total_bytes == 0) {
    if (block_count > 0) {
      TU_LOG_DRV("  SCSI case 2 (Hn < Di) or case 3 (Hn < Do) \r\n");
      status = MSC_CSW_STATUS_PHASE_ERROR;
    } else {
      // no data transfer, only exist in complaint test suite
    }
  } else {
    if (SCSI_CMD_READ_10 == cbw->command[0] && !is_data_in(cbw->dir)) {
      TU_LOG_DRV("  SCSI case 10 (Ho <> Di)\r\n");
      status = MSC_CSW_STATUS_PHASE_ERROR;
    } else if (SCSI_CMD_WRITE_10 == cbw->command[0] && is_data_in(cbw->dir)) {
      TU_LOG_DRV("  SCSI case 8 (Hi <> Do)\r\n");
      status = MSC_CSW_STATUS_PHASE_ERROR;
    } else if (0 == block_count || (cbw->total_bytes >> 16) >= block_count) { // or block size > 16-bit, without a divide
      TU_LOG_DRV("  SCSI case 4 Hi > Dn (READ10) or case 9 Ho > Dn (WRITE10) \r\n");
      status = MSC_CSW_STATUS_FAILED;
    } else if (cbw->total_bytes / block_count == 0) {
      TU_LOG_DRV(" Computed block size = 0. SCSI case 7 Hi < Di (READ10) or case 13 Ho < Do (WRIT10)\r\n");
      status = MSC_CSW_STATUS_PHASE_ERROR;
    } else {
      // nothing to do
    }
  }

  return status;
}

static bool proc_stage_status(mscd_interface_t *p_msc) {
  uint8_t rhport = p_msc->rhport;
  msc_cbw_t const *p_cbw = &p_msc->cbw;

  // skip status if epin is currently stalled, will do it when received Clear Stall request
  if (!usbd_edpt_stalled(rhport, p_msc->ep_in)) {
    if ((p_cbw->total_bytes > p_msc->xferred_len) && is_data_in(p_cbw->dir)) {
      // 6.7 The 13 Cases: case 5 (Hi > Di): STALL before status
      // TU_LOG_DRV("  SCSI case 5 (Hi > Di): %lu > %lu\r\n", p_cbw->total_bytes, p_msc->xferred_len);
      usbd_edpt_stall(rhport, p_msc->ep_in);
    } else {
      TU_ASSERT(send_csw(p_msc));
    }
  }

  #if TU_CHECK_MCU(OPT_MCU_CXD56)
  // WORKAROUND: cxd56 has its own nuttx usb stack which does not forward Set/ClearFeature(Endpoint) to DCD.
  // There is no way for us to know when EP is un-stall, therefore we will unconditionally un-stall here and
  // hope everything will work
  if (usbd_edpt_stalled(rhport, p_msc->ep_in)) {
    usbd_edpt_clear_stall(rhport, p_msc->ep_in);
    send_csw(p_msc);
  }
  #endif
  return true;
}

//--------------------------------------------------------------------+
// Weak stubs: invoked if no strong implementation is available
//--------------------------------------------------------------------+
TU_ATTR_WEAK void tud_msc_read10_complete_cb(uint8_t lun) {
  (void) lun;
}

TU_ATTR_WEAK void tud_msc_write10_complete_cb(uint8_t lun) {
  (void) lun;
}

/* 【本仓补丁】CBW 信息钩子：命令开始时给出总 block_count/起始 LBA；应用可覆盖。 */
TU_ATTR_WEAK void tud_msc_cbw_info_cb(uint8_t lun, uint32_t lba, uint16_t block_count, bool fua) {
  (void) lun; (void) lba; (void) block_count; (void) fua;
}

TU_ATTR_WEAK void tud_msc_scsi_complete_cb(uint8_t lun, uint8_t const scsi_cmd[16]) {
  (void) lun;
  (void) scsi_cmd;
}

TU_ATTR_WEAK uint8_t tud_msc_get_maxlun_cb(void) {
  return 1;
}

TU_ATTR_WEAK bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject) {
  (void) lun;
  (void) power_condition;
  (void) start;
  (void) load_eject;
  return true;
}

TU_ATTR_WEAK bool tud_msc_prevent_allow_medium_removal_cb(uint8_t lun, uint8_t prohibit_removal, uint8_t control) {
  (void) lun;
  (void) prohibit_removal;
  (void) control;
  return true;
}

TU_ATTR_WEAK int32_t tud_msc_request_sense_cb(uint8_t lun, void* buffer, uint16_t bufsize) {
  (void) lun;
  (void) buffer;
  (void) bufsize;
  return sizeof(scsi_sense_fixed_resp_t);
}

TU_ATTR_WEAK bool tud_msc_is_writable_cb(uint8_t lun) {
  (void) lun;
  return true;
}

//--------------------------------------------------------------------+
// Debug
//--------------------------------------------------------------------+
#if CFG_TUSB_DEBUG >= CFG_TUD_MSC_LOG_LEVEL

TU_ATTR_UNUSED tu_static tu_lookup_entry_t const _msc_scsi_cmd_lookup[] = {
  { .key = SCSI_CMD_TEST_UNIT_READY              , .data = "Test Unit Ready" },
  { .key = SCSI_CMD_INQUIRY                      , .data = "Inquiry" },
  { .key = SCSI_CMD_MODE_SELECT_6                , .data = "Mode_Select 6" },
  { .key = SCSI_CMD_MODE_SENSE_6                 , .data = "Mode_Sense 6" },
  { .key = SCSI_CMD_START_STOP_UNIT              , .data = "Start Stop Unit" },
  { .key = SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL , .data = "Prevent/Allow Medium Removal" },
  { .key = SCSI_CMD_READ_CAPACITY_10             , .data = "Read Capacity10" },
  { .key = SCSI_CMD_REQUEST_SENSE                , .data = "Request Sense" },
  { .key = SCSI_CMD_READ_FORMAT_CAPACITY         , .data = "Read Format Capacity" },
  { .key = SCSI_CMD_READ_10                      , .data = "Read10" },
  { .key = SCSI_CMD_WRITE_10                     , .data = "Write10" }
};

TU_ATTR_UNUSED tu_static tu_lookup_table_t const _msc_scsi_cmd_table = {
  .count = TU_ARRAY_SIZE(_msc_scsi_cmd_lookup),
  .items = _msc_scsi_cmd_lookup
};

#endif

//--------------------------------------------------------------------+
// APPLICATION API
//--------------------------------------------------------------------+
bool tud_msc_set_sense(uint8_t lun, uint8_t sense_key, uint8_t add_sense_code, uint8_t add_sense_qualifier) {
  (void) lun;
  _mscd_itf.sense_key           = sense_key;
  _mscd_itf.add_sense_code      = add_sense_code;
  _mscd_itf.add_sense_qualifier = add_sense_qualifier;
  return true;
}

TU_ATTR_ALWAYS_INLINE static inline void set_sense_medium_not_present(uint8_t lun) {
  // default sense is NOT READY, MEDIUM NOT PRESENT
  (void) tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
}

static void proc_async_io_done(void *bytes_io) {
  mscd_interface_t *p_msc = &_mscd_itf;
  TU_VERIFY(p_msc->pending_io, );
  const int32_t nbytes = (int32_t) (intptr_t) bytes_io;
  const uint8_t cmd = p_msc->cbw.command[0];

  p_msc->pending_io = false;
  switch (cmd) {
    case SCSI_CMD_READ_10:
      proc_read_io_data(p_msc, nbytes);
      break;

    case SCSI_CMD_WRITE_10:
      proc_write_io_data(p_msc, (uint32_t) nbytes, nbytes);
      break;

    default:
      // 【本仓补丁】无数据 SCSI 命令的异步完成（SYNCHRONIZE CACHE）：
      // 成功 ⇒ 进入 STATUS 阶段发 CSW；失败 ⇒ 按 SCSI 失败处理。
      if (nbytes < 0) {
        // 【本仓补丁】应用已设置 sense（deferred write error 的 MEDIUM ERROR）时不覆盖；
        // 只有回调没给 sense 才用默认 NOT READY/0x3A。
        if (p_msc->sense_key == 0) {
          set_sense_medium_not_present(p_msc->cbw.lun);
        }
        fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
      } else {
        p_msc->stage = MSC_STAGE_STATUS;
      }
      break;
  }

  // send status if stage is transitioned to STATUS
  if (p_msc->stage == MSC_STAGE_STATUS) {
    proc_stage_status(p_msc);
  }
}

bool tud_msc_async_io_done(int32_t bytes_io, bool in_isr) {
  // Precheck to avoid queueing multiple RW done callback
  TU_VERIFY(_mscd_itf.pending_io);
  // 【本仓补丁】仅 READ/WRITE 的 0 字节是错误；无数据 SCSI 命令
  // （SYNCHRONIZE CACHE）用 0 表示成功（RISK-USB-06）。
  const uint8_t cmd = _mscd_itf.cbw.command[0];
  if ((bytes_io == 0) && ((cmd == SCSI_CMD_READ_10) || (cmd == SCSI_CMD_WRITE_10))) {
    bytes_io = TUD_MSC_RET_ERROR; // 0 is treated as error, no reason to call this with BUSY here
  }
  usbd_defer_func(proc_async_io_done, (void *) (intptr_t) bytes_io, in_isr);
  return true;
}

//--------------------------------------------------------------------+
// USBD Driver API
//--------------------------------------------------------------------+
void mscd_init(void) {
  TU_LOG_INT(CFG_TUD_MSC_LOG_LEVEL, sizeof(mscd_interface_t));
  tu_memclr(&_mscd_itf, sizeof(mscd_interface_t));
}

bool mscd_deinit(void) {
  return true; // nothing to do
}

void mscd_reset(uint8_t rhport) {
  (void) rhport;
  // 【本仓补丁】会话结束：协议栈仍持有的 chunk buffer 必须归还，否则应用侧 ring 泄漏。
  // 已转给应用（OUT ASYNC 之后）的 buffer 由槽在 FTL 完成后归还，这里不碰。
  if ((_mscd_itf.io_buf != NULL) && _mscd_itf.io_buf_class_owned && !_mscd_itf.io_buf_app_ref) {
    tud_msc_xfer_buf_put_cb(_mscd_itf.io_buf);
  }
  tu_memclr(&_mscd_itf, sizeof(mscd_interface_t));
}

uint16_t mscd_open(uint8_t rhport, tusb_desc_interface_t const * itf_desc, uint16_t max_len) {
  // only support SCSI's BOT protocol
  TU_VERIFY(TUSB_CLASS_MSC    == itf_desc->bInterfaceClass &&
            MSC_SUBCLASS_SCSI == itf_desc->bInterfaceSubClass &&
            MSC_PROTOCOL_BOT  == itf_desc->bInterfaceProtocol, 0);
  uint16_t const drv_len = sizeof(tusb_desc_interface_t) + 2*sizeof(tusb_desc_endpoint_t);
  TU_ASSERT(max_len >= drv_len, 0); // Max length must be at least 1 interface + 2 endpoints

  mscd_interface_t * p_msc = &_mscd_itf;
  p_msc->itf_num = itf_desc->bInterfaceNumber;
  p_msc->rhport = rhport;

  // Open endpoint pair
  TU_ASSERT(usbd_open_edpt_pair(rhport, tu_desc_next(itf_desc), 2, TUSB_XFER_BULK, &p_msc->ep_out, &p_msc->ep_in), 0);

  // Prepare for Command Block Wrapper
  TU_ASSERT(prepare_cbw(p_msc), drv_len);

  return drv_len;
}

static void proc_bot_reset(mscd_interface_t* p_msc) {
  p_msc->stage       = MSC_STAGE_CMD;
  p_msc->total_len   = 0;
  p_msc->xferred_len = 0;
  p_msc->sense_key           = 0;
  p_msc->add_sense_code      = 0;
  p_msc->add_sense_qualifier = 0;
}

// Invoked when a control transfer occurred on an interface of this class
// Driver response accordingly to the request and the transfer stage (setup/data/ack)
// return false to stall control endpoint (e.g unsupported request)
bool mscd_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const * request) {
  if (stage != CONTROL_STAGE_SETUP) {
    return true; // nothing to do with DATA & ACK stage
  }

  mscd_interface_t* p_msc = &_mscd_itf;

  // Clear Endpoint Feature (stall) for recovery
  if ( TUSB_REQ_TYPE_STANDARD     == request->bmRequestType_bit.type      &&
       TUSB_REQ_RCPT_ENDPOINT     == request->bmRequestType_bit.recipient &&
       TUSB_REQ_CLEAR_FEATURE     == request->bRequest                    &&
       TUSB_REQ_FEATURE_EDPT_HALT == request->wValue ) {
    uint8_t const ep_addr = tu_u16_low(request->wIndex);

    if (p_msc->stage == MSC_STAGE_NEED_RESET) {
      // reset recovery is required to recover from this stage
      // Clear Stall request cannot resolve this -> continue to stall endpoint
      usbd_edpt_stall(rhport, ep_addr);
    } else {
      if (ep_addr == p_msc->ep_in) {
        if (p_msc->stage == MSC_STAGE_STATUS) {
          // resume sending SCSI status if we are in this stage previously before stalled
          TU_ASSERT(send_csw(p_msc));
        }
      } else if (ep_addr == p_msc->ep_out) {
        if (p_msc->stage == MSC_STAGE_CMD) {
          // part of reset recovery (probably due to invalid CBW) -> prepare for new command
          // Note: skip if already queued previously
          if (usbd_edpt_ready(rhport, p_msc->ep_out)) {
            TU_ASSERT(prepare_cbw(p_msc));
          }
        }
      } else {
        // nothing to do
      }
    }

    return true;
  }

  // From this point only handle class request only
  TU_VERIFY(request->bmRequestType_bit.type == TUSB_REQ_TYPE_CLASS);

  switch ( request->bRequest ) {
    case MSC_REQ_RESET:
      TU_LOG_DRV("  MSC BOT Reset\r\n");
      TU_VERIFY(request->wValue == 0 && request->wLength == 0);
      proc_bot_reset(p_msc); // driver state reset
      tud_control_status(rhport, request);
    break;

    case MSC_REQ_GET_MAX_LUN: {
      TU_LOG_DRV("  MSC Get Max Lun\r\n");
      TU_VERIFY(request->wValue == 0 && request->wLength == 1);

      uint8_t maxlun = tud_msc_get_maxlun_cb();
      TU_VERIFY(maxlun != 0);
      maxlun--; // MAX LUN is minus 1 by specs
      tud_control_xfer(rhport, request, &maxlun, 1);
      break;
    }

    default: return false; // stall unsupported request
  }

  return true;
}

bool mscd_xfer_cb(uint8_t rhport, uint8_t ep_addr, xfer_result_t event, uint32_t xferred_bytes) {
  (void) event;

  mscd_interface_t* p_msc = &_mscd_itf;
  msc_cbw_t * p_cbw = &p_msc->cbw;
  msc_csw_t * p_csw = &p_msc->csw;

  switch (p_msc->stage) {
    case MSC_STAGE_CMD: {
      //------------- new CBW received -------------//
      // Complete IN while waiting for CMD is usually Status of previous SCSI op, ignore it
      if (ep_addr != p_msc->ep_out) {
        return true;
      }

      const uint32_t signature = tu_le32toh(tu_unaligned_read32(_mscd_epbuf.buf));

      if (!(xferred_bytes == sizeof(msc_cbw_t) && signature == MSC_CBW_SIGNATURE)) {
        // BOT 6.6.1 If CBW is not valid stall both endpoints until reset recovery
        TU_LOG_DRV("  SCSI CBW is not valid\r\n");
        p_msc->stage = MSC_STAGE_NEED_RESET;
        usbd_edpt_stall(rhport, p_msc->ep_in);
        usbd_edpt_stall(rhport, p_msc->ep_out);
        return false;
      }

      memcpy(p_cbw, _mscd_epbuf.buf, sizeof(msc_cbw_t));

      TU_LOG_DRV("  SCSI Command [Lun%u]: %s\r\n", p_cbw->lun, tu_lookup_find(&_msc_scsi_cmd_table, p_cbw->command[0]));
      // TU_LOG_MEM(CFG_TUD_MSC_LOG_LEVEL, p_cbw, xferred_bytes, 2);

      p_csw->signature    = MSC_CSW_SIGNATURE;
      p_csw->tag          = p_cbw->tag;
      p_csw->data_residue = 0;
      p_csw->status       = MSC_CSW_STATUS_PASSED;

      /*------------- Parse command and prepare DATA -------------*/
      p_msc->stage = MSC_STAGE_DATA;
      p_msc->total_len = p_cbw->total_bytes;
      p_msc->xferred_len = 0;

      // Read10 or Write10
      if ((SCSI_CMD_READ_10 == p_cbw->command[0]) || (SCSI_CMD_WRITE_10 == p_cbw->command[0])) {
        uint8_t const status = rdwr10_validate_cmd(p_cbw);

        if (status != MSC_CSW_STATUS_PASSED) {
          fail_scsi_op(p_msc, status);
        } else if (p_cbw->total_bytes > 0) {
          if (SCSI_CMD_READ_10 == p_cbw->command[0]) {
            proc_read10_cmd(p_msc);
          } else {
            proc_write10_cmd(p_msc);
          }
        } else {
          // no data transfer, only exist in complaint test suite
          p_msc->stage = MSC_STAGE_STATUS;
        }
      } else {
        // For other SCSI commands
        // 1. OUT : queue transfer (invoke app callback after done)
        // 2. IN & Zero: Process if is built-in, else Invoke app callback. Skip DATA if zero length
        if ((p_cbw->total_bytes > 0) && !is_data_in(p_cbw->dir)) {
          if (p_cbw->total_bytes > MSC_EPBUF_SIZE) {
            TU_LOG_DRV("  SCSI reject non READ10/WRITE10 with large data\r\n");
            fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
          } else {
            // Didn't check for case 9 (Ho > Dn), which requires examining scsi command first
            // but it is OK to just receive data then responded with failed status
            TU_ASSERT(usbd_edpt_xfer(rhport, p_msc->ep_out, _mscd_epbuf.buf, (uint16_t) p_msc->total_len, false));
          }
        } else {
          // First process if it is a built-in commands
          int32_t resplen = proc_builtin_scsi(p_cbw->lun, p_cbw->command, _mscd_epbuf.buf, MSC_EPBUF_SIZE);

          // Invoke user callback if not built-in
          if ((resplen < 0) && (p_msc->sense_key == 0)) {
            resplen = tud_msc_scsi_cb(p_cbw->lun, p_cbw->command, _mscd_epbuf.buf,
                                      (uint16_t) tu_min32(p_msc->total_len, MSC_EPBUF_SIZE));
          }

          // 【本仓补丁】无数据 SCSI 命令（SYNCHRONIZE CACHE）的异步完成：
          // 应用层返回 TUD_MSC_RET_ASYNC 时保持 pending_io，等
          // tud_msc_async_io_done() 到达后再进入 STATUS 阶段（RISK-USB-06）。
          if ((resplen == TUD_MSC_RET_ASYNC) && (p_cbw->total_bytes == 0)) {
            p_msc->pending_io = true;
            return true;
          }

          if (resplen < 0) {
            // unsupported command
            TU_LOG_DRV("  SCSI unsupported or failed command\r\n");
            fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
          } else if (resplen == 0) {
            if (p_cbw->total_bytes > 0) {
              // 6.7 The 13 Cases: case 4 (Hi > Dn)
              // TU_LOG_DRV("  SCSI case 4 (Hi > Dn): %lu\r\n", p_cbw->total_bytes);
              fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
            } else {
              // case 1 Hn = Dn: all good
              p_msc->stage = MSC_STAGE_STATUS;
            }
          } else {
            if (p_cbw->total_bytes == 0) {
              // 6.7 The 13 Cases: case 2 (Hn < Di)
              // TU_LOG_DRV("  SCSI case 2 (Hn < Di): %lu\r\n", p_cbw->total_bytes);
              fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
            } else {
              // cannot return more than host expect
              p_msc->total_len = tu_min32((uint32_t)resplen, p_cbw->total_bytes);
              TU_ASSERT(usbd_edpt_xfer(rhport, p_msc->ep_in, _mscd_epbuf.buf, (uint16_t) p_msc->total_len, false));
            }
          }
        }
      }
      break;
    }

    case MSC_STAGE_DATA:
      TU_LOG_DRV("  SCSI Data [Lun%u]\r\n", p_cbw->lun);
      TU_ASSERT(xferred_bytes <= CFG_TUD_MSC_EP_BUFSIZE); // sanity check to avoid buffer overflow
      // TU_LOG_MEM(CFG_TUD_MSC_LOG_LEVEL, _mscd_epbuf.buf, xferred_bytes, 2);

      if (SCSI_CMD_READ_10 == p_cbw->command[0]) {
        p_msc->xferred_len += xferred_bytes;

        // 【本仓补丁】IN 传输完成，缓冲归还给应用 ring。
        // xferred_bytes == 0 是 BUSY 伪完成（应用还没填数据），缓冲要留着重试。
        if (xferred_bytes > 0U) {
          tud_msc_xfer_buf_put_cb(p_msc->io_buf);
          p_msc->io_buf = NULL;
          p_msc->io_buf_class_owned = false;
          p_msc->io_buf_app_ref = false;
        }

        if ( p_msc->xferred_len >= p_msc->total_len ) {
          // Data Stage is complete
          p_msc->stage = MSC_STAGE_STATUS;
        }else {
          proc_read10_cmd(p_msc);
        }
      } else if (SCSI_CMD_WRITE_10 == p_cbw->command[0]) {
        proc_write10_host_data(p_msc, xferred_bytes);
      } else {
        p_msc->xferred_len += xferred_bytes;

        // OUT transfer, invoke callback if needed
        if ( !is_data_in(p_cbw->dir) ) {
          int32_t cb_result = tud_msc_scsi_cb(p_cbw->lun, p_cbw->command, _mscd_epbuf.buf, (uint16_t) p_msc->total_len);

          // 【本仓补丁】带数据阶段的 SCSI 命令（UNMAP）也允许异步完成：
          // 保持 pending_io，等 tud_msc_async_io_done() 到达后再进入 STATUS。
          if (cb_result == TUD_MSC_RET_ASYNC) {
            p_msc->pending_io = true;
            return true;
          }

          if ( cb_result < 0 ) {
            // unsupported command
            TU_LOG_DRV("  SCSI unsupported command\r\n");
            fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
          }else {
            // TODO haven't implement this scenario any further yet
          }
        }

        if ( p_msc->xferred_len >= p_msc->total_len ) {
          // Data Stage is complete
          p_msc->stage = MSC_STAGE_STATUS;
        } else {
          // This scenario with command that take more than one transfer is already rejected at Command stage
          TU_BREAKPOINT();
        }
      }
    break;

    case MSC_STAGE_STATUS:
      // processed immediately after this switch, supposedly to be empty
    break;

    case MSC_STAGE_STATUS_SENT:
      // Status phase is complete
      if ((ep_addr == p_msc->ep_in) && (xferred_bytes == sizeof(msc_csw_t))) {
        TU_LOG_DRV("  SCSI Status [Lun%u] = %u\r\n", p_cbw->lun, p_csw->status);
        // TU_LOG_MEM(CFG_TUD_MSC_LOG_LEVEL, p_csw, xferred_bytes, 2);

        // Invoke complete callback if defined
        // Note: There is racing issue with samd51 + qspi flash testing with arduino
        // if complete_cb() is invoked after queuing the status.
        switch (p_cbw->command[0]) {
          case SCSI_CMD_READ_10:
            tud_msc_read10_complete_cb(p_cbw->lun);
            break;

          case SCSI_CMD_WRITE_10:
            tud_msc_write10_complete_cb(p_cbw->lun);
            break;

          default:
            tud_msc_scsi_complete_cb(p_cbw->lun, p_cbw->command);
            break;
        }

        if (!usbd_edpt_stalled(rhport, p_msc->ep_out)) {
          TU_ASSERT(prepare_cbw(p_msc));
        } else {
          p_msc->stage = MSC_STAGE_CMD;
        }
      } else {
        // Any xfer ended here is considered unknown error, ignore it
        TU_LOG1("  Warning expect SCSI Status but received unknown data\r\n");
      }
      break;

    default: break; // nothing to do
  }

  if (p_msc->stage == MSC_STAGE_STATUS) {
    TU_ASSERT(proc_stage_status(p_msc));
  }

  return true;
}

/*------------------------------------------------------------------*/
/* SCSI Command Process
 *------------------------------------------------------------------*/

// return response's length (copied to buffer). Negative if it is not an built-in command or indicate Failed status (CSW)
// In case of a failed status, sense key must be set for reason of failure
static int32_t proc_builtin_scsi(uint8_t lun, uint8_t const scsi_cmd[16], uint8_t* buffer, uint32_t bufsize) {
  (void)bufsize; // TODO refractor later
  int32_t resplen;

  mscd_interface_t* p_msc = &_mscd_itf;

  switch (scsi_cmd[0]) {
    case SCSI_CMD_TEST_UNIT_READY:
      resplen = 0;
      if (!tud_msc_test_unit_ready_cb(lun)) {
        // Failed status response
        resplen = -1;

        // set default sense if not set by callback
        if (p_msc->sense_key == 0) {
          set_sense_medium_not_present(lun);
        }
      }
      break;

    case SCSI_CMD_START_STOP_UNIT: {
      resplen = 0;
      scsi_start_stop_unit_t const* start_stop = (scsi_start_stop_unit_t const*)scsi_cmd;
      if (!tud_msc_start_stop_cb(lun, start_stop->power_condition, start_stop->start, start_stop->load_eject)) {
        // Failed status response
        resplen = -1;

        // set default sense if not set by callback
        if (p_msc->sense_key == 0) {
          set_sense_medium_not_present(lun);
        }
      }
      break;
    }

    case SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL: {
      resplen = 0;
      scsi_prevent_allow_medium_removal_t const* prevent_allow = (scsi_prevent_allow_medium_removal_t const*)scsi_cmd;
      if (!tud_msc_prevent_allow_medium_removal_cb(lun, prevent_allow->prohibit_removal, prevent_allow->control)) {
        // Failed status response
        resplen = -1;

        // set default sense if not set by callback
        if (p_msc->sense_key == 0) {
          set_sense_medium_not_present(lun);
        }
      }
      break;
    }

    case SCSI_CMD_READ_CAPACITY_10: {
      uint32_t block_count;
      uint32_t block_size;
      uint16_t block_size_u16;

      tud_msc_capacity_cb(lun, &block_count, &block_size_u16);
      block_size = (uint32_t)block_size_u16;

      // Invalid block size/count from callback, possibly unit is not ready
      // stall this request, set sense key to NOT READY
      if (block_count == 0 || block_size == 0) {
        resplen = -1;

        // set default sense if not set by callback
        if (p_msc->sense_key == 0) {
          set_sense_medium_not_present(lun);
        }
      } else {
        scsi_read_capacity10_resp_t read_capa10;

        read_capa10.last_lba = tu_htonl(block_count-1);
        read_capa10.block_size = tu_htonl(block_size);

        resplen = sizeof(read_capa10);
        TU_VERIFY(0 == tu_memcpy_s(buffer, bufsize, &read_capa10, (size_t) resplen));
      }
      break;
    }

    case SCSI_CMD_READ_FORMAT_CAPACITY: {
      scsi_read_format_capacity_data_t read_fmt_capa = {
        .list_length = 8,
        .block_num = 0,
        .descriptor_type = 2, // formatted media
        .block_size_u16 = 0
      };

      uint32_t block_count;
      uint16_t block_size;

      tud_msc_capacity_cb(lun, &block_count, &block_size);

      // Invalid block size/count from callback, possibly unit is not ready
      // stall this request, set sense key to NOT READY
      if (block_count == 0 || block_size == 0) {
        resplen = -1;

        // set default sense if not set by callback
        if (p_msc->sense_key == 0) {
          set_sense_medium_not_present(lun);
        }
      } else {
        read_fmt_capa.block_num = tu_htonl(block_count);
        read_fmt_capa.block_size_u16 = tu_htons(block_size);

        resplen = sizeof(read_fmt_capa);
        TU_VERIFY(0 == tu_memcpy_s(buffer, bufsize, &read_fmt_capa, (size_t) resplen));
      }
      break;
    }

    case SCSI_CMD_INQUIRY: {
      scsi_inquiry_resp_t *inquiry_rsp = (scsi_inquiry_resp_t *) buffer;
      tu_memclr(inquiry_rsp, sizeof(scsi_inquiry_resp_t));
      inquiry_rsp->is_removable = 1;
      inquiry_rsp->version = 2;
      inquiry_rsp->response_data_format = 2;
      inquiry_rsp->additional_length = sizeof(scsi_inquiry_resp_t) - 5;

      resplen = (int32_t) tud_msc_inquiry2_cb(lun, inquiry_rsp, bufsize);
      if (resplen == 0) {
        // stub callback with no response, use v1 callback
        tud_msc_inquiry_cb(lun, inquiry_rsp->vendor_id, inquiry_rsp->product_id, inquiry_rsp->product_rev);
        resplen = sizeof(scsi_inquiry_resp_t);
      }
      break;
    }

    case SCSI_CMD_MODE_SENSE_6: {
      // 【本仓补丁】先问应用；返回 >0 表示应用提供了完整响应（含 mode page）。
      int32_t app_resplen = tud_msc_mode_sense_cb(lun, scsi_cmd[2] & 0x3F, buffer, (uint16_t) bufsize);
      if (app_resplen > 0) {
        resplen = app_resplen;
        break;
      }

      scsi_mode_sense6_resp_t mode_resp = {
        .data_len = 3,
        .medium_type = 0,
        .write_protected = false,
        .reserved = 0,
        .block_descriptor_len = 0 // no block descriptor are included
      };

      bool writable = tud_msc_is_writable_cb(lun);

      mode_resp.write_protected = !writable;

      resplen = sizeof(mode_resp);
      TU_VERIFY(0 == tu_memcpy_s(buffer, bufsize, &mode_resp, (size_t) resplen));
      break;
    }

    case SCSI_CMD_REQUEST_SENSE: {
      scsi_sense_fixed_resp_t sense_rsp = {
        .response_code = 0x70, // current, fixed format
        .valid = 1
      };

      sense_rsp.add_sense_len = sizeof(scsi_sense_fixed_resp_t) - 8;
      sense_rsp.sense_key = (uint8_t)(p_msc->sense_key & 0x0F);
      sense_rsp.add_sense_code = p_msc->add_sense_code;
      sense_rsp.add_sense_qualifier = p_msc->add_sense_qualifier;

      resplen = sizeof(sense_rsp);
      TU_VERIFY(0 == tu_memcpy_s(buffer, bufsize, &sense_rsp, (size_t) resplen));

      // request sense callback could overwrite the sense data
      resplen = tud_msc_request_sense_cb(lun, buffer, (uint16_t)bufsize);

      // Clear sense data after copy
      (void) tud_msc_set_sense(lun, 0, 0, 0);
      break;
    }

    default: resplen = -1;
      break;
  }

  return resplen;
}

// 【本仓补丁】应用归还 chunk buffer 后的单次重试：只恢复被暂停的那一个 chunk。
// 不在 get 失败处自行重排事件——tud_task 会把同一轮事件抽干，重排会饿死主循环。
static void proc_io_retry(void* arg) {
  mscd_interface_t* p_msc = (mscd_interface_t*) arg;
  if (!p_msc->wait_buf || p_msc->stage != MSC_STAGE_DATA) {
    return;
  }
  p_msc->wait_buf = false;
  if (p_msc->io_buf != NULL) {
    return; // 已由正常路径取到缓冲并开始传输
  }
  if (p_msc->cbw.command[0] == SCSI_CMD_READ_10) {
    proc_read10_cmd(p_msc);
  } else if (p_msc->cbw.command[0] == SCSI_CMD_WRITE_10) {
    proc_write10_cmd(p_msc);
  }
}

// 【本仓补丁】应用侧归还 chunk buffer 后通知协议栈：恢复被暂停的 chunk。
void tud_msc_xfer_buf_available(void) {
  if (_mscd_itf.wait_buf) {
    usbd_defer_func(proc_io_retry, &_mscd_itf, false);
  }
}

static void proc_read10_cmd(mscd_interface_t* p_msc) {
  msc_cbw_t const* p_cbw = &p_msc->cbw;
  uint16_t const block_sz = rdwr10_get_blocksize(p_cbw); // already verified non-zero
  TU_VERIFY(block_sz != 0, );
  // Adjust lba & offset with transferred bytes
  uint32_t const lba = rdwr10_get_lba(p_cbw->command) + (p_msc->xferred_len / block_sz);
  uint32_t const offset = p_msc->xferred_len % block_sz;

  // 【本仓补丁】命令起点：把 CBW 的总 block_count/起始 LBA 交给应用。
  if (p_msc->xferred_len == 0U) {
    tud_msc_cbw_info_cb(p_cbw->lun, rdwr10_get_lba(p_cbw->command), rdwr10_get_blockcount(p_cbw), false);
  }

  // remaining bytes capped at class buffer
  int32_t nbytes = (int32_t)tu_min32(CFG_TUD_MSC_EP_BUFSIZE, p_cbw->total_bytes - p_msc->xferred_len);

  // 【本仓补丁】取应用缓冲；BUSY 重试时沿用同一块（io_buf 非空）。
  if (p_msc->io_buf == NULL) {
    p_msc->io_buf = tud_msc_xfer_buf_get_cb((uint32_t) nbytes);
    if (p_msc->io_buf == NULL) {
      p_msc->wait_buf = true;
      return;
    }
    p_msc->wait_buf = false;
    p_msc->io_buf_class_owned = true;
    p_msc->io_buf_app_ref     = false;
  }

  p_msc->pending_io = true;
  nbytes = tud_msc_read10_cb(p_cbw->lun, lba, offset, p_msc->io_buf, (uint32_t)nbytes);
  if (nbytes != TUD_MSC_RET_ASYNC) {
    p_msc->pending_io = false;
    p_msc->io_buf_app_ref = false;
    proc_read_io_data(p_msc, nbytes);
  } else {
    p_msc->io_buf_app_ref = true; // 应用槽持有（FTL 可能正在写）
  }
}

static void proc_read_io_data(mscd_interface_t* p_msc, int32_t nbytes) {
  const uint8_t rhport = p_msc->rhport;
  if (nbytes > 0) {
    TU_ASSERT(usbd_edpt_xfer(rhport, p_msc->ep_in, p_msc->io_buf, (uint16_t) nbytes, false),);
  } else {
    // nbytes is status
    switch (nbytes) {
      case TUD_MSC_RET_ERROR:
        // error -> endpoint is stalled & status in CSW set to failed
        TU_LOG_DRV("  IO read() failed\r\n");
        // 【本仓补丁】应用已设置 sense 时不覆盖（deferred write error）。
        if (p_msc->sense_key == 0) {
          set_sense_medium_not_present(p_msc->cbw.lun);
        }
        // 【本仓补丁】应用没有接管缓冲：归还给应用侧 ring。
        if (p_msc->io_buf != NULL) {
          tud_msc_xfer_buf_put_cb(p_msc->io_buf);
          p_msc->io_buf = NULL;
          p_msc->io_buf_class_owned = false;
          p_msc->io_buf_app_ref = false;
        }
        fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
        break;

      case TUD_MSC_RET_BUSY:
        // not ready yet -> fake a transfer complete so that this driver callback will fire again
        dcd_event_xfer_complete(rhport, p_msc->ep_in, 0, XFER_RESULT_SUCCESS, false);
        break;

      default: break; // nothing to do
    }
  }
}

static void proc_write10_cmd(mscd_interface_t* p_msc) {
  msc_cbw_t const* p_cbw = &p_msc->cbw;
  const bool writable = tud_msc_is_writable_cb(p_cbw->lun);

  if (!writable) {
    // Not writable, complete this SCSI op with error
    // Sense = Write protected
    (void) tud_msc_set_sense(p_cbw->lun, SCSI_SENSE_DATA_PROTECT, 0x27, 0x00);
    fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
    return;
  }

  // 【本仓补丁】命令起点：把 CBW 的总 block_count/起始 LBA 交给应用（WRITE 带 FUA）。
  if (p_msc->xferred_len == 0U) {
    tud_msc_cbw_info_cb(p_cbw->lun, rdwr10_get_lba(p_cbw->command), rdwr10_get_blockcount(p_cbw), (p_cbw->command[1] & 0x08U) != 0U);
  }

  // remaining bytes capped at class buffer
  uint16_t nbytes = (uint16_t)tu_min32(CFG_TUD_MSC_EP_BUFSIZE, p_cbw->total_bytes - p_msc->xferred_len);

  // 【本仓补丁】取应用缓冲；没有空闲 buffer 就延后重试（主机端表现为 NAK）。
  if (p_msc->io_buf == NULL) {
    p_msc->io_buf = tud_msc_xfer_buf_get_cb(nbytes);
    if (p_msc->io_buf == NULL) {
      p_msc->wait_buf = true;
      return;
    }
    p_msc->wait_buf = false;
    p_msc->io_buf_class_owned = true;
    p_msc->io_buf_app_ref     = false;
  }

  // Write10 callback will be called later when usb transfer complete
  TU_ASSERT(usbd_edpt_xfer(p_msc->rhport, p_msc->ep_out, p_msc->io_buf, nbytes, false),);
}

// process new data arrived from WRITE10
static void proc_write10_host_data(mscd_interface_t* p_msc, uint32_t xferred_bytes) {
  msc_cbw_t const* p_cbw = &p_msc->cbw;
  uint16_t const block_sz = rdwr10_get_blocksize(p_cbw); // already verified non-zero
  TU_VERIFY(block_sz != 0, );

  // Adjust lba & offset with transferred bytes
  uint32_t const lba = rdwr10_get_lba(p_cbw->command) + (p_msc->xferred_len / block_sz);
  uint32_t const offset = p_msc->xferred_len % block_sz;

  p_msc->pending_io = true;
  int32_t nbytes =  tud_msc_write10_cb(p_cbw->lun, lba, offset, (uint8_t*) p_msc->io_buf, xferred_bytes);
  if (nbytes != TUD_MSC_RET_ASYNC) {
    p_msc->pending_io = false;
    proc_write_io_data(p_msc, xferred_bytes, nbytes);
  } else {
    // 【本仓补丁】应用已接管该 chunk 的缓冲（ASYNC），协议栈不再持有；
    // 完成时由应用槽归还。io_buf 保留到 accepted 分支统一清空。
    p_msc->io_buf_class_owned = false;
    p_msc->io_buf_app_ref     = true;
  }
}

static void proc_write_io_data(mscd_interface_t* p_msc, uint32_t xferred_bytes, int32_t nbytes) {
  if (nbytes < 0) {
    // nbytes is status
    switch (nbytes) {
      case TUD_MSC_RET_ERROR:
        // IO error -> failed this scsi op
        TU_LOG_DRV("  IO write() failed\r\n");
        // 【本仓补丁】应用已设置 sense 时不覆盖（deferred write error）。
        if (p_msc->sense_key == 0) {
          set_sense_medium_not_present(p_msc->cbw.lun);
        }
        // 【本仓补丁】应用没有接管缓冲：归还给应用侧 ring。
        // 已经被应用接管（ASYNC）的 buffer 由槽在完成后归还，这里不能重复归还。
        if ((p_msc->io_buf != NULL) && (p_msc->io_buf_class_owned)) {
          tud_msc_xfer_buf_put_cb(p_msc->io_buf);
        }
        p_msc->io_buf = NULL;
        p_msc->io_buf_class_owned = false;
        p_msc->io_buf_app_ref     = false;
        fail_scsi_op(p_msc, MSC_CSW_STATUS_FAILED);
        break;

      default: break; // nothing to do
    }
  } else {
    if ((uint32_t)nbytes < xferred_bytes) {
      // Application consume less than what we got including TUD_MSC_RET_BUSY (0)
      const uint32_t left_over = xferred_bytes - (uint32_t)nbytes;
      if (nbytes > 0) {
        memmove(p_msc->io_buf, (uint8_t*) p_msc->io_buf + nbytes, left_over);
      }

      // fake a transfer complete with adjusted parameters --> callback will be invoked with adjusted parameters
      dcd_event_xfer_complete(p_msc->rhport, p_msc->ep_out, left_over, XFER_RESULT_SUCCESS, false);
    } else {
      // Application consume all bytes in our buffer
      p_msc->xferred_len += xferred_bytes;

      // 【本仓补丁】chunk 被应用接受：同步全消费（应用没接管）时协议栈归还；
      // ASYNC 路径的 buffer 已归应用，由槽自行归还。
      if ((p_msc->io_buf != NULL) && (p_msc->io_buf_class_owned)) {
        tud_msc_xfer_buf_put_cb(p_msc->io_buf);
      }
      p_msc->io_buf = NULL;
      p_msc->io_buf_class_owned = false;
      p_msc->io_buf_app_ref     = false;

      if (p_msc->xferred_len >= p_msc->total_len) {
        // Data Stage is complete
        p_msc->stage = MSC_STAGE_STATUS;
      } else {
        // prepare to receive more data from host
        proc_write10_cmd(p_msc);
      }
    }
  }
}

#endif
