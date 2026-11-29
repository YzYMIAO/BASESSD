#ifndef PLATFORM_WATCHDOG_H
#define PLATFORM_WATCHDOG_H

#include "bit_ops.h"
#include "ssd_types.h" /* BYTE/WORD/DWORD/QWORD */

#include <stdbool.h>
#include <stdint.h>

/*
 * 存储主控看门狗抽象接口（共享逻辑在 src/platform/watchdog.c，SoC 适配在
 * src/platform/<soc>/watchdog_port.c）。
 *
 * 本头零 HAL 类型：IWDG/WWDG 句柄、实例号与中断号一律留在 SoC 侧。
 */

/*
 * 存储主控的健康域。一个域只能在状态机发生“已验证的前进”后上报心跳，
 * 不能因为任务被调度过一次就上报。例如 NAND 域应在 R/B# 状态变化、DMA 完成
 * 或命令状态推进后上报，而不是在等待 Ready 的轮询循环中无条件上报。
 */
typedef enum WATCHDOG_DOMAIN_E
{
    STORAGE_WDG_DOMAIN_SCHEDULER = 0,
    STORAGE_WDG_DOMAIN_HOST,
    STORAGE_WDG_DOMAIN_NAND,
    STORAGE_WDG_DOMAIN_FTL,
    STORAGE_WDG_DOMAIN_GC,
    STORAGE_WDG_DOMAIN_DMA,
    STORAGE_WDG_DOMAIN_POWER,
    STORAGE_WDG_DOMAIN_COUNT
} wdg_domain_e;

/* 将某个域转换成 required_domains 使用的位图，例如 HOST | NAND | FTL。 */
#define STORAGE_WDG_DOMAIN_MASK(domain) BIT(domain)

typedef enum WATCHDOG_FAULT_E
{
    STORAGE_WDG_FAULT_NONE = 0,           /* 当前健康，允许继续喂 IWDG。 */
    STORAGE_WDG_FAULT_DOMAIN_TIMEOUT,     /* 一个必需域在 deadline 前没有前进。 */
    STORAGE_WDG_FAULT_WWDG_WINDOW_MISSED, /* Supervisor 太晚运行，错过 WWDG 窗口。 */
    STORAGE_WDG_FAULT_WWDG_EARLY_WAKEUP,  /* WWDG 即将复位前产生了 EWI。 */
    STORAGE_WDG_FAULT_REFRESH_FAILED      /* HAL 刷新 IWDG/WWDG 失败；锁存后停喂。 */
} wdg_fault_e;

/*
 * 可选的局部恢复回调，例如重置 NAND channel 或重置 PCIe 控制器。
 * 回调必须是有时间上限的，不得在其中轮询等待或再次喂狗。返回 true 仅表示已接受
 * 恢复请求，不会清除全局 fault，也不会恢复 IWDG 喂狗；必需域超时后仍以硬复位和
 * FTL journal/checkpoint 恢复作为一致性保障。
 */
typedef BOOL (*storage_wdg_recovery_hook_fn_t)(wdg_domain_e domain, wdg_fault_e fault);

typedef struct STORAGE_WATCHDOG_CONFIG_S
{
    /*
     * IWDG 使用 LSI。超时 = (reload + 1) * prescaler / f_LSI；必须大于最长合法
     * 操作并留 LSI 频率误差余量，例如 NAND 擦除、读重试或受控掉电提交。
     */
    DWORD iwdg_prescaler;
    DWORD iwdg_reload;

    /*
     * 位图中置位的域是“本周期必需健康”的域。每个置位域必须在自己的 timeout 内
     * 调用 storage_wdg_report_progress()；timeout=0 被视为配置错误并立即判超时。
     */
    DWORD required_domains;
    DWORD domain_timeout_ms[STORAGE_WDG_DOMAIN_COUNT];

    /*
     * WWDG 依赖 PCLK 和严格调度节奏，因此可选。其作用是发现 Supervisor 过快或
     * 过慢运行；IWDG 仍是最终、独立时钟驱动的复位保障。
     */
    BOOL  enable_wwdg;
    DWORD wwdg_prescaler;
    DWORD wwdg_counter;
    DWORD wwdg_window;

    /*
     * 根据 PCLK1、prescaler、counter、window 算出的软件合法窗口，单位 ms。
     * service() 只会在 min <= elapsed <= max 时刷新 WWDG。min/max 应比理论窗口
     * 略窄，为时钟误差、时间戳粒度和高优先级中断延迟预留余量。
     */
    DWORD wwdg_refresh_min_ms;
    DWORD wwdg_refresh_max_ms;
} storage_wdg_cfg_s;

typedef struct STORAGE_WATCHDOG_STATUS_S
{
    BOOL         initialized;                                 /* 硬件和软件状态是否已经完成初始化。 */
    BOOL         iwdg_feeding;                                /* false 表示已故障锁存，不会再刷新 IWDG。 */
    BOOL         wwdg_enabled;                                /* 本次配置是否启用了 WWDG。 */
    BOOL         wwdg_early_warning;                          /* 是否已经收到 WWDG 的 EWI。 */
    wdg_fault_e  fault;                                       /* 首个故障原因，锁存后不被后续故障覆盖。 */
    wdg_domain_e fault_domain;                                /* 首个超时或异常关联的健康域。 */
    DWORD        last_progress_ms[STORAGE_WDG_DOMAIN_COUNT];  /* 各域最后前进时刻。 */
    DWORD        recovery_attempts[STORAGE_WDG_DOMAIN_COUNT]; /* 每域本次启动的恢复请求次数。 */
} storage_wdg_status_s;

/* 配置 IWDG 与可选 WWDG，并以当前系统毫秒计数作为所有域的初始心跳时刻。 */
BOOL storage_wdg_init(const storage_wdg_cfg_s *config);

/* 在正常 I/O 开始前注册有界的局部恢复回调。 */
void storage_wdg_set_recovery_hook(storage_wdg_recovery_hook_fn_t hook);

/* 在指定状态机确认前进时调用，用当前毫秒计数更新该域心跳。 */
void storage_wdg_report_progress(wdg_domain_e domain);

/* 单一 Supervisor 任务或主循环周期调用，执行全部健康判定和唯一的硬件喂狗。 */
void storage_wdg_service(void);

/*
 * 长同步操作（CLI format / bbt --erase / 出厂扫描）的显式喂狗点。
 *
 * 这些操作在**主循环上下文内联执行**，期间 timer 任务不转；本函数按 ≤10 ms 节流
 * 上报 scheduler 域并执行 Supervisor 的硬件喂狗。语义是「主循环仍在故意推进一个
 * **已知有界**的操作」，不是「卡死了也喂」——调用点必须是有界循环/同步泵。
 * ⚠ 只在主循环上下文调用（同步泵也可能由完成派发链进入；**绝不在 ISR**）；
 *   未初始化或已锁存故障时为 no-op。
 */
void storage_wdg_kick(void);

/*
 * 调度器任务入口：由 timer_scheduler_poll() 在主循环上下文调用。
 * 任务实现属于看门狗模块，main.c 只负责把它装配进系统静态任务表。
 */
void storage_watchdog_task(void *context, DWORD now_ms);

/* 获取状态快照，供 UART CLI、崩溃转储或遥测读取。 */
void storage_wdg_get_status(storage_wdg_status_s *status);

/* WWDG_IRQHandler 调用；它只分发中断，不在 IRQ 上下文执行应用级恢复。 */
void storage_wdg_wwdg_irq_handler(void);

/*
 * ---- 共享入口：由 port 侧的中断回调调用 ----
 */

/* WWDG 提前唤醒中断的业务处理（enabled 判断 + 锁存故障）。 */
void storage_wdg_wwdg_early_wakeup(void);

/*
 * ---- port 接口：由 src/platform/<soc>/watchdog_port.c 实现 ----
 */
BOOL watchdog_port_iwdg_init(DWORD prescaler, DWORD reload);
BOOL watchdog_port_wwdg_init(DWORD prescaler, DWORD counter, DWORD window);
/* 刷新失败必须回传：静默丢弃会让 Supervisor 误以为硬件仍在受控。 */
BOOL watchdog_port_iwdg_refresh(void);
BOOL watchdog_port_wwdg_refresh(void);
void watchdog_port_wwdg_irq_handler(void);
/* 系统单调毫秒计数（域超时用；SysTick/HAL tick）。 */
DWORD watchdog_port_now_ms(void);

#endif /* PLATFORM_WATCHDOG_H */
