/************************************************************************************************/
/**
* @file               common.c
* @author             MCU Ecosystem Development Team
* @brief              通用函数或本外设相关的配置实现函数。
*                     模板只保留系统时钟与独立看门狗；新增外设时在此按需追加
*                     xxx_init()，并在 common.h 里增加声明。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include "common.h"

/*-------------------------------------------functions------------------------------------------*/
/* PVD 掉电检测参数（3.3V 供电）： */
#define PVD_FALL_LEVEL                  PMU_PVD_LEVEL_7     /* 下降阈值 3.00 V（上升 3.09 V） */
#define PVD_FILTER_TICKS                PVD_FILTER_TIME_1024CLK /* SYSCLK 48 MHz 下约 21 µs 滤毛刺 */

/**
* @brief  电源监测 PVD 初始化（掉电消隐用）
* @retval 无
* @note   选中下降+上升两个跳变沿：VDD 跌破 3.0 V 产生中断让显示层关 LCD 偏压/背光，
*         回升到 3.09 V 再产生中断恢复显示。必须开 PMU 时钟（APB1）。
*         中断处理见 interrupts.c 的 PVD_IRQHandler。
*/
void pvd_init(void)
{
    std_pvd_init_t pvd;

    std_rcc_apb1_clk_enable(RCC_PERIPH_CLK_PMU);

    std_pmu_struct_init(&pvd);
    pvd.action = PMU_PVD_ACTION_INTERRUPT;
    pvd.level = PVD_FALL_LEVEL;
    pvd.alarm_type = PMU_PVD_FALLING | PMU_PVD_RISING;
    pvd.filter_clock = PVD_FILTER_CLK_SYSCLK;
    pvd.filter_enable = PVD_FILTER_TIME_ENABLE;
    pvd.filter_time = PVD_FILTER_TICKS;
    std_pmu_pvd_init(&pvd);

    std_pmu_pvd_enable();
    std_pmu_clear_pvd_interrupt_flag();
    std_pmu_pvd_interrupt_enable();

    NVIC_SetPriority(PVD_IRQn, NVIC_PRIO_0);
    NVIC_ClearPendingIRQ(PVD_IRQn);
    NVIC_EnableIRQ(PVD_IRQn);
}

/**
* @brief  系统时钟配置
* @retval 无
* @note   RCH 48MHz 作为系统时钟；AHB/APB 均不分频（PCLK = 48MHz）。
*         注意 LPUART1 的内核时钟是 RCH 经预分频（常用 /2 ≈ 24MHz），
*         与 UART1/UART2 直接用 PCLK 不同，用时见芯片手册。
*/
void system_clock_config(void)
{
    uint32_t ahbdiv_tmp;

    /* 设置Flash读访问等待时间 */
    std_flash_set_latency(FLASH_LATENCY_1CLK);

    /* 使能RCH */
    std_rcc_rch_enable();
    while(!std_rcc_get_rch_ready());

    /* 备份AHB分频参数 */
    ahbdiv_tmp = std_rcc_get_ahbdiv();
    /* 配置AHB最大分频：128分频 */
    std_rcc_set_ahbdiv(RCC_HCLK_DIV128);

    /* 切换RCH4到RCH48 */
    std_rcc_set_rch_source(RCC_RCH_FREQ_48M);

    /* 恢复AHB分频参数 */
    std_rcc_set_ahbdiv(ahbdiv_tmp);

    /* 设置系统时钟源为RCH */
    std_rcc_set_sysclk_source(RCC_SYSCLK_SRC_RCH);
    while(std_rcc_get_sysclk_source() != RCC_SYSCLK_SRC_STATUS_RCH);

    /* 设置AHB分频因子 */
    std_rcc_set_ahbdiv(RCC_HCLK_DIV1);
    /* 设置APB分频因子 */
    std_rcc_set_apbdiv(RCC_PCLK_DIV1);

    SystemCoreClockUpdate();
}

/**
* @brief  独立看门狗初始化（溢出周期约4.1s，空闲线程负责喂狗）
* @retval 无
* @note   IWDG由内部LSI驱动，与主时钟无关，启动后只能靠复位停止；
*         调试halt（断点/单步）时通过DBG寄存器冻结计数，不会触发复位。
*         喂狗在 main() 注册的空闲线程钩子里（rt_thread_idle_sethook），
*         任何线程死循环/死等都会饿死idle → 约4.1s后复位恢复。
*/
void iwdg_init(void)
{
    /* 使能DBG模块时钟，核halt时冻结IWDG，保证断点调试体验 */
    std_rcc_apb2_clk_enable(RCC_PERIPH_CLK_DBG);
    std_dbg_apb1_hold_enable(DBG_PERIPH_IWDG);

    /* 解锁CFG寄存器，配置溢出周期后启动（此后无法停止） */
    std_iwdg_write_access_enable();
    std_iwdg_set_overflow_period(IWDG_OVERFLOW_PERIOD_4096);
    std_iwdg_start();
}
