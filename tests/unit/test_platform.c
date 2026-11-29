/*
 * test_platform.c — /platform/dma/：NAND FMC 页数据 MDMA 验证（真 NAND，破坏性）
 *
 * 目的：
 *   ① 验证产品页数据面（MDMA mem2mem）能读/写 FMC NAND 数据窗口；
 *   ② 验证裸数据与完整 CRC/加扰/BCH 路径的数据一致；
 *   ③ 验证通道池、MDMA 中断超时等平台边界。
 *
 * 用例合并：
 *   - page_roundtrip：两页、裸数据；先写读基线，再做 MDMA 读/MDMA 写；
 *     每次擦除后先读回并断言全 0xFF，避免“擦除没生效 + 旧数据 PAA 恰好相同”
 *     把 DMA 写失败掩盖掉。
 *   - page_roundtrip_full_path：同一流程，CRC/加扰/BCH 开。
 *
 * ⚠ 破坏性：固定块 TEST_BLOCK / 页 TEST_PAGE、TEST_PAGE+1；运行前卸 USB，
 *   跑完 format + POR。只在目标板跑（R4）。
 */

#include "test_platform.h"

#include "dma.h"
#include "fc_interface.h"
#include "fc_test_common.h"
#include "ftl_config.h"
#include "munit.h"
#include "nand_config.h"
#include "nand_data.h"
#include "platform.h"
#include "ssd_types.h"

#include <stdbool.h>
#include <string.h>

/* 裸页：CRC/加扰关、BCH RAW、不 RAID。 */
static const fc_cmd_cfg_s s_raw_erase_cfg = {
    .operation = OP_ERASE_BLOCK,
    .crc       = FC_CRC_DISABLE,
    .random    = FC_RANDOM_DISABLE,
    .ldpc      = FC_ECC_MODE_LDPC_RAW,
    .raid      = FC_RAID_MODE_NORMAL,
};

static const fc_cmd_cfg_s s_raw_prog_cfg = {
    .operation = OP_NORMAL_PROGRAM_PAGE,
    .crc       = FC_CRC_DISABLE,
    .random    = FC_RANDOM_DISABLE,
    .ldpc      = FC_ECC_MODE_LDPC_RAW,
    .raid      = FC_RAID_MODE_NORMAL,
};

static const fc_cmd_cfg_s s_raw_read_cfg = {
    .operation = OP_NORMAL_READ_PAGE_WITH_DATA_OUT,
    .crc       = FC_CRC_DISABLE,
    .random    = FC_RANDOM_DISABLE,
    .ldpc      = FC_ECC_MODE_LDPC_RAW,
    .raid      = FC_RAID_MODE_NORMAL,
};

/* 完整数据路径：CRC 开、加扰开、BCH normal。 */
static const fc_cmd_cfg_s s_full_prog_cfg = {
    .operation = OP_NORMAL_PROGRAM_PAGE,
    .crc       = FC_CRC_ENABLE,
    .random    = FC_RANDOM_ENABLE,
    .ldpc      = FC_ECC_MODE_NORMAL,
    .raid      = FC_RAID_MODE_NORMAL,
};

static const fc_cmd_cfg_s s_full_read_cfg = {
    .operation = OP_NORMAL_READ_PAGE_WITH_DATA_OUT,
    .crc       = FC_CRC_ENABLE,
    .random    = FC_RANDOM_ENABLE,
    .ldpc      = FC_ECC_MODE_NORMAL,
    .raid      = FC_RAID_MODE_NORMAL,
};

static void *platform_setup(const MunitParameter params[], void *user_data)
{
    void *fixture = test_setup(params, user_data);

    dma_nand_test_set_irq_enabled(true);
    return fixture;
}

static void platform_teardown(void *fixture)
{
    dma_nand_test_set_irq_enabled(true); /* 负例中途失败也要恢复中断 */
    test_tear_down(fixture);
}

static void assert_status_ok(fc_cmd_status_s status)
{
    munit_assert_uint32(status.status & FC_CMD_STATUS_ERROR_MASK, ==, 0U);
}

static nand_addr_s page_addr(WORD page)
{
    nand_addr_s addr;

    memset(&addr, 0, sizeof(addr));
    addr.block = TEST_BLOCK;
    addr.plane = 0U;
    addr.page  = page;
    return addr;
}

/*
 * 擦除后裸读：数据必须全 0xFF，且 per-CW 只允许 CRC/META/EMPTY 位。
 *
 * 这是 write 用例的负例守卫：如果擦除没生效，旧数据会留在这里，后续 DMA 写
 * 即使完全没发生，读回也可能落回旧 PAA 图案。先把擦除态钉死，DMA 写
 * 的判据才有区分力。
 */
static void verify_page_erased(WORD page)
{
    const BYTE        plane = 0U;
    const BYTE        bm    = TEST_PLANE_BM(plane);
    const nand_addr_s addr  = page_addr(page);
    fc_cmd_s         *cmd;
    fc_desc_id_t      desc_id;
    BYTE              idx     = 0U;
    const DWORD       allowed = FC_CW_STATUS_CRC_ERROR | FC_CW_STATUS_META_ERROR | FC_CW_STATUS_EMPTY;

    cmd = test_cmd_build(&addr, test_plane_cw_bitmap(bm), pba_from_addr(&addr), &s_raw_read_cfg);
    test_memset_read_buffer(cmd);
    SSD_DISCARD(test_submit_wait(cmd));

    desc_id = (fc_desc_id_t)cmd->desc_id;
    while ((desc_id != FC_DESC_ID_INVALID) && (idx < CW_TOTAL_MAX))
    {
        fc_desc_s *desc = fc_descriptor_lookup(desc_id);

        munit_assert_not_null(desc);
        munit_assert_uint32(desc->status & ~allowed, ==, 0U);
        desc_id = (fc_desc_id_t)desc->next_id;
        idx++;
    }

    test_verify_erased(cmd);
    fc_command_release(cmd->cmd_id);
}

/*
 * 一轮页实验：擦除 → 擦除态校验 → 写/读基线 → MDMA 读 → 擦除态校验 →
 * MDMA 写 → 再读。
 */
static void run_page_roundtrip(WORD page, const fc_cmd_cfg_s *erase_cfg, const fc_cmd_cfg_s *prog_cfg, const fc_cmd_cfg_s *read_cfg)
{
    const BYTE        plane = 0U;
    const BYTE        bm    = TEST_PLANE_BM(plane);
    const nand_addr_s addr  = page_addr(page);
    const DWORD       meta  = pba_from_addr(&addr);
    fc_cmd_status_s   st;
    BYTE             *data = NULL;
    DWORD             before;

    st = test_erase_block(TEST_BLOCK, bm, erase_cfg);
    assert_status_ok(st);
    verify_page_erased(page);

    /* 基线：证明这一页本身可写可读。 */
    st = test_prog_page(TEST_BLOCK, bm, page, prog_cfg, NULL);
    assert_status_ok(st);

    st = test_read_page(TEST_BLOCK, bm, page, meta, read_cfg, &data);
    assert_status_ok(st);
    test_verify_page_paa(data, TEST_BLOCK, page, bm);

    /* DMA 读：同一页，数据必须与基线一致。 */
    munit_assert_int(dma_nand_pool_init(), ==, FUNC_STATUS_SUCCESS);
    before = dma_nand_test_read_count();

    st = test_read_page(TEST_BLOCK, bm, page, meta, read_cfg, &data);
    assert_status_ok(st);
    munit_assert_uint32(dma_nand_test_read_count(), >, before);
    test_verify_page_paa(data, TEST_BLOCK, page, bm);

    /* 重新擦除并钉死 0xFF：之后 DMA 写失败不会碰巧读回旧 PAA。 */
    st = test_erase_block(TEST_BLOCK, bm, erase_cfg);
    assert_status_ok(st);
    verify_page_erased(page);

    /* DMA 写 → 读：证明 DMA 写的数据真的落到 NAND。 */
    before = dma_nand_test_write_count();

    st = test_prog_page(TEST_BLOCK, bm, page, prog_cfg, NULL);
    assert_status_ok(st);
    munit_assert_uint32(dma_nand_test_write_count(), >, before);

    st = test_read_page(TEST_BLOCK, bm, page, meta, read_cfg, &data);
    assert_status_ok(st);
    test_verify_page_paa(data, TEST_BLOCK, page, bm);
}

/*
 * 负例：屏蔽 MDMA 中断后，数据搬移仍由硬件完成，但完成状态永远到不了 DONE。
 * 后端必须靠超时失败，不能误报成功——这是「完成由中断推进」的硬证据。
 */
static void run_irq_off_timeout(WORD page)
{
    const BYTE        plane      = 0U;
    const BYTE        bm         = TEST_PLANE_BM(plane);
    const nand_addr_s addr       = page_addr(page);
    const DWORD       meta       = pba_from_addr(&addr);
    fc_cmd_status_s   completion = {0};
    DWORD             before;

    dma_nand_test_set_irq_enabled(false);

    before = dma_nand_test_read_count();

    fc_cmd_s *cmd = test_cmd_build(&addr, test_plane_cw_bitmap(bm), meta, &s_raw_read_cfg);
    test_memset_read_buffer(cmd);
    munit_assert_int(fc_submit(cmd->cmd_id), ==, FC_STATUS_OK);

    /* 中断被屏蔽，DMA 状态停在 BUSY；等后端超时把命令收尾。
     * 同时记录单次 fc_service 的最大耗时：UOP 异步化后任何一次调用都不应
     * 卡满超时窗口；旧的阻塞数据阶段会在 DATA_OUT 那一次直接卡满 100 ms。 */
    const DWORD deadline       = platform_now_ms() + (NAND_DATA_TIMEOUT_MS * 2U);
    DWORD       max_service_ms = 0U;
    BYTE        completed      = 0U;

    while ((platform_now_ms() < deadline) && (completed == 0U))
    {
        const DWORD t0 = platform_now_ms();

        SSD_DISCARD(fc_service());

        const DWORD service_ms = platform_now_ms() - t0;

        if (service_ms > max_service_ms)
        {
            max_service_ms = service_ms;
        }
        if (fc_poll_completion(&completion) == FC_STATUS_OK)
        {
            completed = 1U;
        }
    }

    munit_assert_uint32(completed, ==, 1U);
    munit_assert_uint32(max_service_ms, <, NAND_DATA_TIMEOUT_MS / 2U);
    munit_assert_uint32(completion.status & FC_CMD_STATUS_TIMEOUT, !=, 0U);
    munit_assert_uint32(dma_nand_test_read_count(), >, before);

    fc_command_release(cmd->cmd_id);
    dma_nand_test_set_irq_enabled(true);
}

/*
 * 通道池不按 target 分区：16 条硬件通道全部可被申请，第 17 条失败；
 * 归还后可再次申请。判据是硬件上限，不是某个 target 的固定配额。
 */
static MunitResult test_platform_channel_pool(const MunitParameter params[], void *data)
{
    SSD_DISCARD(params);
    SSD_DISCARD(data);

    BYTE ch[DMA_NAND_CHANNEL_COUNT];
    BYTE extra = DMA_NAND_CHANNEL_NONE;

    munit_assert_int(dma_nand_pool_init(), ==, FUNC_STATUS_SUCCESS);

    for (BYTE i = 0U; i < DMA_NAND_CHANNEL_COUNT; i++)
    {
        munit_assert_true(dma_nand_channel_alloc(true, &ch[i]));
    }
    munit_assert_false(dma_nand_channel_alloc(true, &extra));

    for (BYTE i = 0U; i < DMA_NAND_CHANNEL_COUNT; i++)
    {
        dma_nand_channel_free(ch[i]);
    }

    /* 归还后可用，且方向可按需切换。 */
    munit_assert_true(dma_nand_channel_alloc(false, &ch[0]));
    dma_nand_channel_free(ch[0]);

    test_trace_summary("dma channel_pool: %u channels, 17th alloc rejected, free/reuse ok", DMA_NAND_CHANNEL_COUNT);
    return MUNIT_OK;
}

static MunitResult test_platform_page_roundtrip(const MunitParameter params[], void *data)
{
    SSD_DISCARD(params);
    SSD_DISCARD(data);

    test_trace_begin();

    /* 两页：覆盖页地址变化；同一块只擦一次不够，roundtrip 内部每页独立擦。 */
    run_page_roundtrip(TEST_PAGE, &s_raw_erase_cfg, &s_raw_prog_cfg, &s_raw_read_cfg);
    run_irq_off_timeout(TEST_PAGE);
    run_page_roundtrip(TEST_PAGE + 1U, &s_raw_erase_cfg, &s_raw_prog_cfg, &s_raw_read_cfg);

    test_trace_summary("dma page_roundtrip: pages=%hu,%hu; erase->0xFF; DMA baseline; DMA read; IRQ-off timeout; DMA write; DMA read",
                       TEST_PAGE,
                       TEST_PAGE + 1U);
    return MUNIT_OK;
}

static MunitResult test_platform_page_roundtrip_full_path(const MunitParameter params[], void *data)
{
    SSD_DISCARD(params);
    SSD_DISCARD(data);

    test_trace_begin();

    /* 擦除态校验仍用裸读；写/读走 CRC + 加扰 + BCH。 */
    run_page_roundtrip(TEST_PAGE, &s_raw_erase_cfg, &s_full_prog_cfg, &s_full_read_cfg);

    test_trace_summary("dma page_roundtrip_full_path: CRC+random+BCH, page=%hu", TEST_PAGE);
    return MUNIT_OK;
}

MunitTest g_platform_dma_tests[] = {
    {            "channel_pool",             test_platform_channel_pool, platform_setup, platform_teardown, MUNIT_TEST_OPTION_NONE, NULL},
    {          "page_roundtrip",           test_platform_page_roundtrip, platform_setup, platform_teardown, MUNIT_TEST_OPTION_NONE, NULL},
    {"page_roundtrip_full_path", test_platform_page_roundtrip_full_path, platform_setup, platform_teardown, MUNIT_TEST_OPTION_NONE, NULL},
    {                      NULL,                                   NULL,           NULL,              NULL, MUNIT_TEST_OPTION_NONE, NULL},
};
