#ifndef FC_POOL_H
#define FC_POOL_H

/*
 * fc_pool.h — FC 池私有契约（仅 fc.c / fc_pool.c 使用）
 *
 * 对外 API 在 fc_interface.h；控制器/调度器共享定义在 fc_internal.h。
 * FTL/HIL/测试不得 include 本文件（不在公共 include 目录链上）。
 *
 * 存放内容：
 *   - 池簿记状态枚举（命令 / buffer）
 *   - buffer 池的一行（一个 CW 的 528B 存储）
 *   - 池初始化、状态写闸门、链校验与释放原语
 *   - 状态/归属字段由调用方在已验证下标上直接读，不提供单字段 getter
 */

#include "fc_interface.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /* ── 缓冲区池的一行：一个 CW 的 528B 存储 + 16B padding（H50：数组类型用 _arr_t）── */
    typedef BYTE fc_buffer_cw_arr_t[FC_BUFFER_POOL_STRIDE];

    /* 前向声明：完整定义在 fc_internal.h（避免池头反向依赖控制器头）。 */
    typedef struct FC_CONTROLLER_S fc_ctl_s;

    /* ── 命令 / buffer 状态枚举 ── */
    typedef enum FC_COMMAND_STATE_E
    {
        FC_COMMAND_STATE_FREE = 0U, /* 空闲 */
        FC_COMMAND_STATE_ALLOCATED, /* 已分配（可配置 desc/buffer） */
        FC_COMMAND_STATE_QUEUED,    /* 已提交到 SQ/HSQ */
        FC_COMMAND_STATE_ACTIVE,    /* 已出队，NAND 执行中 */
        FC_COMMAND_STATE_COMPLETED  /* 完成项已入 CQ（可释放） */
    } fc_cmd_state_e;

    typedef enum FC_BUFFER_STATE_E
    {
        FC_BUFFER_STATE_FREE     = 0U, /* 未占用 */
        FC_BUFFER_STATE_OCCUPIED = 1U, /* 已分配给某条命令 */
    } fc_buf_state_e;

    /**
     * @brief 提交前的一次性 desc 链完整校验（归属 + 坐标 + 唯一性 + buffer +
     *        同 plane 行一致 + multi-plane 覆盖）。
     * @note 由 fc_submit / fc_submit_batch 无条件调用（debug ASSERT + release 拒绝）。
     * @note 不通过 = 归属不符 / 越段 / CW 重复 / buffer 未占用 / 同 plane 行地址不一致 /
     *       数据命令 multi-plane 覆盖不全 / multi_plane 越界 / cmd->paa 的 plane 越界。
     */
    BOOL fc_pool_chain_check(const fc_ctl_s *controller, fc_cmd_id_t cmd_id);

    /* 池状态 / 归属数组由 fc.c / fc_pool.c 在已验证的下标上直接读；
     * 状态写走下面的唯一 setter，不提供单字段 getter。 */

    /**
     * @brief 命令状态唯一 setter：只允许状态机定义的转移。
     * @note 非法转移：debug 停机；release 拒绝写入（ASSERT_REJECT_VOID），避免静默
     *       破坏状态机。本函数是状态字段的唯一写点，调用方不重复判定同一转移。
     */
    void fc_pool_command_state_set(fc_ctl_s *controller, fc_cmd_id_t cmd_id, fc_cmd_state_e next);

    /**
     * @brief 沿命令的 desc 链归还全部 buffer，并把各 desc 的 buffer_id 抹成 INVALID。
     * @note 只动 buffer，不动 desc 链、不动命令槽位；幂等（已 INVALID 的跳过）。
     */
    void fc_pool_command_release_buffers(fc_ctl_s *controller, fc_cmd_id_t cmd_id);

    /**
     * @brief 释放命令：沿链释放 desc+buffer，命令槽位回 FREE（FREE 幂等）。
     * @note ID 越界、或状态是 QUEUED/ACTIVE 时，release 下也拒绝，
     *       不释放任何资源（守卫在碰 desc 链/buffer 之前）。
     */
    void fc_pool_command_release(fc_ctl_s *controller, fc_cmd_id_t cmd_id);

    /**
     * @brief 回滚一条尚未提交的「上层申请 buffer」命令：释放 desc/命令槽，
     *        但保留 buffer（OCCUPIED、owner 清回 INVALID）。
     * @note 只允许 state == ALLOCATED 且 buf_own 带 ALLOC_BY_UPPER；
     *       供 FTL wbuf 在建链/提交失败时保留数据、下一轮重试。
     */
    void fc_pool_command_release_keep_buffers(fc_ctl_s *controller, fc_cmd_id_t cmd_id);

    /**
     * @brief 初始化三池本体、簿记数组与空闲链表（不碰队列/调度器/硬件）。
     */
    void fc_pool_init(fc_ctl_s *controller);

#ifdef __cplusplus
}
#endif

#endif /* FC_POOL_H */
