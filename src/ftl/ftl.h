#ifndef FTL_H
#define FTL_H

/*
 * ftl_service — 主循环调度器
 *
 * 每轮 superloop 两段（**泵与 LUN 后端分开**）：
 *   ① ftl_service_pump()   —— **设备级**：[pump] 推进 NAND + 完成泵 + cache 页拷贝。
 *                              全局的 NAND 引擎、完成表与拷贝流水，每轮**只调一次**。
 *   ② ftl_service(ftl)     —— **单 die 后端**：元数据候选池重算 → 写确认结算 →
 *                              cache 序列确认 → scheduler host 补发 → 序列收尾 →
 *                              wbuf 空闲 flush → 后台调度（逐步清单见 ftl_service 契约）。
 *                              对**每一个** die 后端都要调。
 *
 * 三级模式切换依据未决命令数（pending + 组），非"本轮提交了几条 NAND"。
 */

#include "allocator.h"   /* ftl_table_refs_s, super_block_s */
#include "cache_batch.h" /* cache read/write 批次的常量与对 FTL 的尝试入口 */
#include "checkpoint.h"
#include "fc_interface.h"
#include "ftl_cache.h"
#include "ftl_capacity.h"
#include "ftl_config.h"
#include "ftl_confirm.h"
#include "ftl_diag.h"
#include "ftl_flush.h"
#include "ftl_host_io.h"
#include "ftl_interface.h"
#include "ftl_sched.h" /* FTL request scheduler */
#include "ftl_type.h"  /* ftl_io_req_s */
#include "gc.h"
#include "journal.h"
#include "l2p_cache.h"
#include "metadata.h"
#include "migrate.h"
#include "pending.h"
#include "read_recovery.h"
#include "ssd_types.h"
#include "stats.h" /* SSD_STATS_ENABLE（统计专用字段按档裁剪） */
#include "timer.h"
#include "wbuf.h"

#include <stdbool.h>
#include <stdint.h>

/* ── LUN 后端上下文 / 存储装配 ── */

typedef struct FTL_FLAGS_S
{
    BOOL deferred_error; /* 已回执的 cache 页后来失败，下一命令报 ERROR 一次 */
    BOOL bg_suspend;     /* bbt --erase 后整体跳过 Phase 3（无清除路径，只能复位） */
    BOOL md_load_failed; /* Directory 加载失败：有 CP 时拒绝启动 */
    BOOL l2p_defer;      /* L2P region 未就绪的背压信号：drain 不计 stall */
} ftl_flags_s;

typedef struct FTL_STATISTICS_S
{
    DWORD total_writes;   /* 累计 host 编程次数（功能量：mig 判 host 写流） */
    DWORD dangling_total; /* L2P 指向 valid_count==0 的累计覆盖写次数 */
#if SSD_STATS_ENABLE
    DWORD        deferred_taken; /* host 取走 deferred error 的次数（非 FUA 写迟到失败） */
    stats_hist_s rd_copy_us;     /* 读 FC→host 拷贝延迟（µs） */
#endif
} ftl_stats_s;

typedef struct FTL_DEVICE_S
{
    pend_ctx_s        *pending;           /* 全局 pending / group 表 */
    ftl_flags_s        flags;             /* 设备级 deferred_error / bg_suspend / md_load_failed */
    ftl_stats_s        stats;             /* total_writes / dangling_total */
    ftl_cache_stream_s cache_stream;      /* 全局顺序检测 / 预取计划 / 观测 */
    BYTE               l2p_flush_due;     /* timer 置位，sched 后台策略消费 */
    DWORD              cp_barrier;        /* 全局 CP barrier 序号（每个 epoch 起点分配） */
    DWORD              cp_epoch_barrier;  /* 当前 epoch 的 barrier（0 = 无 epoch） */
    BOOL               cp_epoch_active;   /* true = 全局 CP epoch 进行中 */
    BOOL               cp_epoch_commit;   /* true = 所有 die 已 prepare 完成，允许写 Header */
    BOOL               cp_epoch_abort;    /* true = 本 epoch 任一 die 失败 ⇒ 全体不回收 journal */
    DWORD              cp_epoch_hdr_mask; /* 已 durable 写完 Header 的 die 位图 */
    DWORD              cp_epoch_start_ms; /* epoch 起点（platform_now_ms；0 = 无时钟） */
} ftl_dev_s;

typedef struct FTL_CONTEXT_S
{
    ftl_dev_s   *dev;   /* 唯一设备级 FTL 状态 */
    BYTE         die;   /* 紧凑 die 号（本后端在 g_ftl_ctx[] 中的唯一坐标） */
    ftl_topo_s   topo;  /* 本 LUN 后端绑定的 NAND 芯片 */
    l2p_cache_s *cache; /* 本 die 的 L2P owner cache（映射页 owner die） */
    wb_handle_s *wbuf;  /* 页打包写缓冲（装配挂载） */

    ftl_table_refs_s table_refs; /* 五张表引用（按值，可审计） */
    alc_s           *alloc;      /* 全局 allocator 数组中的本 die 元素 */

    l2p_jrn_s      *journal;      /* Journal（装配挂载） */
    md_dir_cache_s *metadata_dir; /* Directory（装配挂载） */
    cp_handle_s    *cp_handle;    /* Checkpoint job（装配挂载） */

    ftl_flush_job_s flush; /* host SYNCHRONIZE CACHE / CLI fl */
    ftl_trim_job_s  trim;  /* CLI tr */

    ftl_sched_s *sched; /* 全局 scheduler 数组中的本 die 元素 */

    mig_handle_s *mig_handle;           /* GC / WL / predict（装配挂载） */
    rr_handle_s   read_recovery_handle; /* 异步恢复 job */
    BYTE         *rr_page_scratch;      /* 恢复整页暂存（装配挂载） */
    BYTE          write_retry_buf[FTL_LBA_PER_PAIR * FTL_IU_BYTES];
} ftl_ctx_s;

/* 每个实际 die 一份完整 FTL 上下文；这是 FTL 唯一的 die 维度数组。
 * 运行时有效项 = DIE_MAX；静态容量 = FTL_DIE_MAX。 */
extern ftl_ctx_s  g_ftl_ctx[FTL_DIE_MAX];
extern ftl_dev_s  g_ftl_dev;
extern pend_ctx_s g_ftl_pending;

/**
 * @brief LUN 后端的 workspace 引用（内部装配结构）
 *
 * 各块由拥有它的模块定义并选定内存域（allocator→SRAM12、cp→SRAM3、
 * md→SRAM4、journal/wbuf→DTCM、migrate/rr→AXI）；本结构只收引用（指针）。
 * 由 ftl_ctx_init 按 die 装配，ftl_init 只绑定指针；
 * 生命周期覆盖全程（完成表的 ctx 会保存这些地址）。
 */
typedef struct FTL_STORAGE_S
{
    const ftl_table_refs_s *table_refs;
    md_dir_cache_s         *metadata_dir;
    l2p_jrn_s              *journal;
    cp_handle_s            *cp_handle;
    mig_handle_s           *migrate;         /* 装配挂载：指针（不减少总 RAM） */
    wb_handle_s            *wbuf;            /* 装配挂载 */
    BYTE                   *rr_page_scratch; /* 装配挂载：FTL_READ_USER_SIZE */
} ftl_storage_s;

/**
 * @brief 初始化 FTL 子系统。
 *
 * @note 描述符只持有指针；workspace 由各模块自持，`ftl_ctx_init` 按 die 取
 *       引用后传入。
 * @note L2P cache 是**设备级共享对象**（同一 (ch,ce) 一份），由 `l2p_device_init`
 *       初始化一次后传入；本函数只绑定指针，不 init、不 set_md_dir。
 * @note storage 指向的数组可能在 NOLOAD 段：启动代码不清零，本函数会显式 memset。
 */
ftl_status_e ftl_init(ftl_ctx_s *ftl, BYTE die, ftl_topo_s topo, l2p_cache_s *cache, const ftl_storage_s *storage);

/**
 * @brief 分配下一个全局 CP barrier 序号（每个 CP 起点调用）。
 *
 * @return 单调递增的 barrier（设备一份）
 */
DWORD ftl_cp_barrier_next(void);

#endif /* FTL_H */
