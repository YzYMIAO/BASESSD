# BASESSD — 开源低成本端到端 SSD 主控固件

> **BASESSD** = **B**are-metal, **A**ffordable, **S**imple, **E**nd-to-end **SSD**。

STM32H743 + MT29F4G08（4 Gb SLC NAND）上的 **DRAM-less 软 SSD 固件原型**：
主机经 USB MSC 把它当作 U 盘访问，固件内部按 HIL / FTL / FC-NAND 分层实现。

> 这是**学习存储主控设计**的原型，不是产品固件。
> 验证结论只对应「验证状态」表中的证据镜像；基线之后的提交不自动继承。

## 关键事实

| 项 | 值 |
|---|---|
| MCU | STM32H743（Cortex-M7），FMC bank 3 接 NAND |
| NAND | Micron MT29F4G08，ONFI 1.0，4 Gb SLC，x8，单颗 / 单 LUN / 双 plane |
| 主机接口 | `USB2_OTG_FS` device，全速 12 Mbps，MSC/BOT，512 B 块 |
| 主机可见容量 | 约 424 MiB |
| 串口 / 调试 | USART1 115200 8N1；J-Link SWD |
| 内存形态 | DRAM-less：32 MB SDRAM 未用，元数据驻留 AXI_RAM / SRAM2 |
| 板卡 | 正点原子 Apollo V2（[资料页](https://www.openedv.com/docs/boards/stm32/zdyz_stm32h743_apolloV2.html)） |

逐项主控对照（主机 PHY / 队列 / DRAM / FC / ECC / DMA / PLP）见
`docs/design/controller_target_features.md`；本平台选择 USB FS、无 host 队列、
DRAM-less、软 FC、BCH、无 RAID/PLP。

## 架构

| 层 | 目录 | 职责 |
|---|---|---|
| HIL | `src/hil/` | USB MSC、UART CLI、请求拆分与排队 |
| FTL | `src/ftl/` | L2P 映射、GC、WL、Journal、Checkpoint、掉电恢复 |
| FC-NAND | `src/fc/` + `src/nand/` | 命令/描述符/缓冲池、UOP 引擎、ECC/CRC、FMC 时序 |
| DRAM | 无独立层 | DRAM-less：元数据常驻片上 SRAM |

分层说明见 `docs/architecture.md`；行业对照见 `docs/design/fc_nand_design.md` §6.2。

## 构建与上板

依赖：`arm-none-eabi-gcc`、`make`、`clang-format`、`python3`。

```sh
make all            # debug 构建（含 format + types-check）
make release        # release 构建
make tests UT=FTL   # UT 编译/链接；UT=FC|FTL|HIL，留空 = 全部
```

产物在 `build/<debug|release>/`。`make tests` **只证明编译与链接**；UT 必须在目标板运行，
本项目不做 host 模拟。CI 只跑构建与链接，不上板。

```sh
./tools/debug_env.sh    # WSL 下启动 JLink 链路
# 之后在 VS Code 用对应 launch 配置烧写 / 调试
```

调试链见 `docs/guides/wsl_debug_environment.md`；CLI 命令以 `help` / `src/hil/cli.c` 为准。

## 验证状态

| 范围 | 结果 | 证据 |
|---|---|---|
| 测试通过版本 | **v1.11**（代码基线 `050ba62`） | DMA/MDMA + 代码规范化批次 |
| debug / release / UT 构建 | 已验证 | 零新告警；`make tests` 仅证链接 |
| release 全量 UT | **318/318，5 SKIP，598.20 s** | [日志](docs/archive/test_logs/2026-11-29_release_ut_full.log)；seed `0x12b4311d` |
| H2testw | **415/423 MB，写 1.04 / 读 1.05 MB/s，0 错误** | 见下截图 |
| CrystalDiskMark 9 | **SEQ1M Q1T1 1.05/1.05；RND4K Q1T1 0.79/0.84 MB/s** | 见下截图 |
| 产品 `release.elf` 的 H2testw/CDM | 未复跑 | 上表为 `release_ut.elf` |

- 证据镜像：`built Nov 29 2026 16:15:26`；测试通过版本 `v1.11`，代码基线 `050ba62`。
- 上述 H2testw/CDM 跑在 **`release_ut.elf`（UT 镜像）**，不是产品 `release.elf`。
- UT 的 5 SKIP：3 个 lifecycle（`init_sequence` / `feature_write_read` / `chain_priority_lock`）
  + 2 个 release-only（`cmd_validate_op_range` / `cmd_validate_set_get_no_desc`）。
- CDM 轮上电为 power-failure recovery；`complete_err=2` 来自两条 L2P 主副本读失败，
  已由备副本接管，host 可见错误为 0。
- 内部 speed（同一轮 UT，0 错误）：
  `ftl_rw` chunk 8/16/32 写 **4081/4018/3137**、读 **3650/3471/3379** KB/s；
  `fc_nand_rw` normal **4025/4000**、cache **4790/4059** KB/s。
- trim、掉电恢复、多配置等未覆盖；基线之后的提交以各自测试记录为准。

### 测试证据

H2testw（`release_ut.elf`，2026-11-29）：

![H2testw 端到端结果（1.04/1.05 MB/s，2026-11-29）](docs/archive/test_logs/h2testw_1040_1050_20261129.png)

CrystalDiskMark 9（`release_ut.elf`，2026-11-29）：

![CDM9 端到端结果（SEQ1M 1.05/1.05，RND4K 0.79/0.84，2026-11-29）](docs/archive/test_logs/cdm9_20261129.png)

## 已知限制

- **DRAM-less**：L2P 等元数据常驻片上 SRAM，容量与性能受 AXI_RAM / SRAM2 预算约束。
- **USB MSC BOT 单命令**：没有 NVMe SQ/CQ/doorbell，也没有原生多队列。
- RAID 关闭；IWDG 关闭。
- NAND 层尚未完全走平台抽象：`src/nand/nand_fmc.c` 直接访问 FMC 窗口。
- 只支持 STM32H743 + MT29F4G08；无 host 侧模拟；多 LUN 路径未上板验证。

## 文档

| 入口 | 内容 |
|---|---|
| `docs/README.md` | 按任务索引的文档地图 |
| `docs/architecture.md` | 分层与平台抽象 |
| `docs/hardware_contract.md` | 硬件契约、内存布局、USB 配置 |
| `docs/design/ftl_design.md` | FTL 主设计 |
| `docs/design/fc_nand_design.md` | FC-NAND 主设计 |
| `docs/design/controller_target_features.md` | 存储主控 SoC 对照与平台取舍 |
| `docs/guides/testing_guide.md` | 测试方法与吞吐结论 |
| `docs/design/known_open_items.md` | 未闭合风险（维护者账本） |
| `CLAUDE.md` | 工程规则与评审判据（不是用户手册） |

## License

项目代码采用 Apache-2.0，见 `LICENSE`。第三方组件（TinyUSB、STM32H743 HAL/CMSIS、μnit）
遵循各自上游条款，见 `THIRD_PARTY_NOTICES.md`。ST 组件许可原文见
`third_party/stm32h743/LICENSE`。

## 问题反馈

仓库公开后，问题与建议请开 GitHub issue。安全敏感问题请先在 issue 中只说明「希望私下沟通」，
不要在公开区贴利用细节。
