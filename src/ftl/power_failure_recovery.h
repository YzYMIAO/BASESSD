#ifndef FTL_POWER_FAILURE_RECOVERY_H
#define FTL_POWER_FAILURE_RECOVERY_H

/*
 * Power Failure Recovery — 掉电恢复启动路径
 *
 * 三类启动场景：
 *
 *   Fresh Start（出厂首次启动）
 *     — 全无 Checkpoint/Journal → 全初始化
 *
 *   Clean Start（干净关机）
 *     — 有 Checkpoint，Journal 已全部回填到 L2P Table
 *     — 块元数据快照有效 ⇒ 加载块元数据 + probe 池块 + 建池（不跑 full metadata rebuild）；否则 full metadata rebuild → carve
 *
 *   Power Failure Recovery（异常掉电）
 *     — 有 Checkpoint，Journal 有未回放的条目（sequence > cp_seq）
 *     — ① 块元数据快照恢复（若有效）② Journal 回放（映射 + valid 增量）③ F4
 *       ④ probe + build_pools；任一步不一致 ⇒ reset → full metadata rebuild → carve
 *
 * 设计文档参考：§8.3 启动恢复完整流程
 */

#include "allocator.h"
#include "checkpoint.h" /* cp_header_s */
#include "ftl_type.h"   /* ftl_ctx_s */
#include "journal.h"
#include "l2p_cache.h"
#include "ssd_types.h"

#include <stdint.h>

/* ── 启动类型 ── */
typedef enum PFR_BOOT_TYPE_E
{
    BOOT_FRESH_START = 0, /* 出厂首次启动 */
    BOOT_CLEAN_START,     /* 干净关机 */
    BOOT_POWER_FAILURE,   /* 异常掉电恢复 */
} pfr_boot_type_e;

/* ── 启动结果 ── */
typedef struct PFR_BOOT_RESULT_S
{
    pfr_boot_type_e boot_type;       /* 启动类型 */
    DWORD           cp_sequence;     /* Checkpoint sequence（0 = 无） */
    DWORD           journal_entries; /* 回放的 Journal entry 数 */
    BOOL            blocks_restored; /* true = 块元数据快照已加载；false = full metadata rebuild 兜底 */
    BOOL            scoped;          /* true = 快照保留，但有降级 region 的旧映射丢失（范围化恢复） */
} pfr_boot_result_s;

/* ── 接口 ── */

/**
 * @brief 判定介质是否需要（重新）格式化（区分 I/O 错误）。
 *
 * @note CP 读不通（IO_ERROR）⇒ **拒绝格式化**，返回 FTL_ERROR——一次瞬时读错不能
 *       变成整片擦除，由调用者停止启动 / 重试。
 */
ftl_status_e pfr_media_check_format(ftl_ctx_s *ftl, BOOL *out_need_format);

/**
 * @brief 全量格式化（擦本实例全部块 + 复位易失元数据状态）。
 *
 * @note 流程：`bbt_format_erase` →（可选）`verify` 逐块擦除体检 → `md_init` →
 *       `cp_initial_record_write` 写当前版本标记。
 * @note 必须在 `ftl_init` 之后、free pool 回填之前调用；`verify=true` 耗时数分钟，
 *       自动格式化路径固定传 false。
 */
ftl_status_e pfr_media_format(ftl_ctx_s *ftl, BOOL verify);

/**
 * @brief 主启动恢复入口（`fc_init` 之后、`ftl_service` 开始之前调用）。
 *
 * @note 流程：扫 Journal / Checkpoint → 判型产出恢复计划（fresh / snapshot /
 *       replay / force-rebuild）→ 执行；快照不可用 ⇒ full metadata rebuild 兜底。
 */
ftl_status_e pfr_boot_recovery(ftl_ctx_s *ftl, pfr_boot_result_s *result);

/**
 * @brief 恢复第一阶段：扫描 CP / 加载块表，不 replay Journal。
 *
 * @note 启动编排对全部 die 先 prepare，再统一 replay；避免跨 die CP 快照覆盖
 *       owner Journal 的 valid_count 增量。
 */
ftl_status_e pfr_boot_prepare(ftl_ctx_s *ftl);

/**
 * @brief 恢复第一阶段（扫描）：只扫 CP / Journal 并判型，不加载块表。
 *
 * @note 多 die 启动编排：全部 die 先 scan → pfr_boot_barrier_consensus →
 *       全部 die load，共识回滚才能发生在加载块表之前。
 */
ftl_status_e pfr_boot_prepare_scan(ftl_ctx_s *ftl);

/** @brief 恢复第一阶段（加载）：按扫描结果加载块元数据快照。 */
ftl_status_e pfr_boot_prepare_load(ftl_ctx_s *ftl);

/**
 * @brief 设备级 CP barrier 共识：全部 die 只认「所有 die 都写过」的最新 barrier。
 *
 * @return true = 共识成立且各 die 已回滚到共识记录；false = 无法达成（拒绝启动）
 *
 * @note 调用时机：全部 die 的 pfr_boot_prepare_scan 之后、pfr_boot_prepare_load 之前。
 */
BOOL pfr_boot_barrier_consensus(void);

/**
 * @brief 恢复第二阶段：按 prepare 结果 replay Journal / 建池 / 收尾。
 */
ftl_status_e pfr_boot_replay(ftl_ctx_s *ftl, pfr_boot_result_s *result);

/**
 * @brief 按固定分区统计 BAD 块（只读 BST，不碰介质）。
 *
 * @note 开机基线：运行期新增 BAD 不在此行体现（下一次开机才计入）。
 */
void pfr_boot_print_bad_areas(const ftl_ctx_s *ftl);

#if defined(FC_NAND_TEST_ENABLE)
/** @brief 测试专用：扫一个物理块的写指针（BOOT-06 hole 判据）。 */
BYTE pfr_test_scan_write_pointer(const ftl_ctx_s *ftl, BYTE plane, WORD block);
#endif

#endif /* FTL_POWER_FAILURE_RECOVERY_H */
