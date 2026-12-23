/************************************************************************************************/
/**
* @file               interrupts.c
* @author             MCU Ecosystem Development Team
* @brief              中断服务程序。
*                     模板只保留 NMI/SVC 与 HardFault 故障打印；
*                     新外设的 ISR（xxx_IRQHandler）在这里追加实现，并在 interrupts.h 声明。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "rtconfig.h"
#include "interrupts.h"
#include "dps_rtt.h"
#include "bsp_rs485.h"
#include "display.h"

/*------------------------------------------variables-------------------------------------------*/
/* Nano头文件未导出当前线程指针（cpuport.c同样自行extern） */
extern rt_thread_t rt_current_thread;

/*-------------------------------------------functions------------------------------------------*/
/******************************************************************************/
/*                        Cortex-M0+ 中断服务程序入口                         */
/******************************************************************************/
/**
* @brief  NMI中断服务程序
* @retval 无
*/
void NMI_Handler(void)
{

}


/**
* @brief  SVC中断服务程序
* @retval 无
*/
void SVC_Handler(void)
{

}


/******************************************************************************/
/*                            外设中断服务程序                                 */
/******************************************************************************/
/* 当前没有外设使用 EXTI0/EXTI1：按键为周期轮询，JHM1400F 轮询状态字，
 * GX1832 单总线为位操作。新外设需要 EXTI 时在这里追加 xxx_IRQHandler，
 * 并在 interrupts.h 声明。 */

/**
* @brief  UART2 中断服务程序（RS485 接收）
* @retval 无
* @note   只压环/清标志，不调用内核 API；帧解析在 app_modbus 线程。
*/
void UART2_IRQHandler(void)
{
    bsp_rs485_rx_isr();
}

/**
* @brief  PVD 电源监测中断（欠压消隐 / 恢复显示）
* @retval 无
* @note   PVD_STATUS=1 表示 VDD 低于阈值：立即关 LCD 偏压和背光，避免掉电过程中
*         显示花屏；回升到阈值以上（上升沿 3.09V）再恢复显示。
*         显示层 power_off/power_on 只用 GPIO 位操作，不调用 RT-Thread API。
*/
void PVD_IRQHandler(void)
{
    static volatile bool s_power_low = false;

    if (std_pmu_get_pvd_interrupt_enable() && std_pmu_get_pvd_interrupt_flag())
    {
        std_pmu_clear_pvd_interrupt_flag();

        if (std_pmu_get_pvd_status())
        {
            if (!s_power_low)
            {
                s_power_low = true;
                display_power_off();
            }
        }
        else
        {
            if (s_power_low)
            {
                s_power_low = false;
                display_power_on();
            }
        }
    }
}

/******************************************************************************/
/*                       RT-Thread 内核接管的中断入口                          */
/******************************************************************************/
/* PendSV_Handler    —— context_rvds.S 中实现（线程上下文切换）               */
/* SysTick_Handler   —— board.c 中实现（系统节拍）                            */
/* HardFault_Handler —— context_rvds.S 中实现（故障上下文栈由EXC_RETURN选择） */


/******************************************************************************/
/*                        HardFault故障处理（本文件强定义）                     */
/******************************************************************************/
/* 覆盖 libcpu/cpuport.c 中 RT_WEAK 版本：不依赖rt_kprintf/内核堆栈——故障时   */
/* 内核与控制台可能正是故障点；改用带超时的裸轮询输出，打印后死循环等IWDG复位。 */
/* 布局与 cpuport.c 的 exception_stack_frame 一致（M0+硬件自动压栈的8个字）。  */
struct fault_stack_frame
{
    uint32_t r0;
    uint32_t r1;
    uint32_t r2;
    uint32_t r3;
    uint32_t r12;
    uint32_t lr;
    uint32_t pc;
    uint32_t psr;
};

/**
* @brief  故障打印：发送单字符（仅RTT）
* @param  c 待发送字符
* @retval 无
* @note   纯内存写零等待，时钟/外设损坏也能打（SEGGER_RTT_Write的锁
*         是PRIMASK保存/恢复，HardFault上下文可安全执行）；
*         DPS_USING_RTT=0时无输出通道，直接丢弃。
*/
static void fault_putc(char c)
{
#if DPS_USING_RTT
    (void)SEGGER_RTT_Write(0, &c, 1);
#else
    (void)c;                    /* 无输出通道：丢弃 */
#endif
}

/**
* @brief  故障打印：发送字符串
* @param  str 待发送字符串
* @retval 无
*/
static void fault_puts(const char *str)
{
    while ('\0' != *str)
    {
        fault_putc(*str++);
    }
}

/**
* @brief  故障打印：按16进制输出32位数
* @param  value 待输出数值
* @retval 无
*/
static void fault_puthex32(uint32_t value)
{
    static const char hex_tab[17] = "0123456789ABCDEF";
    int32_t shift;

    fault_puts("0x");
    for (shift = 28; shift >= 0; shift -= 4)
    {
        fault_putc(hex_tab[(value >> (uint32_t)shift) & 0xFU]);
    }
}

/**
* @brief  HardFault故障处理（覆盖libcpu弱实现，由context_rvds.S调用）
* @param  contex 故障时的硬件压栈帧（线程栈或中断栈，见context_rvds.S）
* @retval 无
* @note   打印寄存器后死循环，由IWDG（约4.1s超时）复位恢复；
*         Cortex-M0+无CFSR/HFSR故障状态寄存器，只能给出压栈现场。
*/
void rt_hw_hard_fault_exception(struct fault_stack_frame *contex)
{
    fault_puts("\r\n!!! HardFault ");

    /* 栈帧来自PSP=线程上下文；来自MSP=中断上下文 */
    if ((uint32_t)contex == __get_PSP())
    {
        fault_puts("in thread");
        if (RT_NULL != rt_current_thread)
        {
            fault_puts(": ");
            fault_puts(rt_current_thread->name);
        }
        fault_puts("\r\n");
    }
    else
    {
        fault_puts("in interrupt context\r\n");
    }

    fault_puts("psr: ");    fault_puthex32(contex->psr);
    fault_puts("\r\n pc: "); fault_puthex32(contex->pc);
    fault_puts("\r\n lr: "); fault_puthex32(contex->lr);
    fault_puts("\r\nr12: "); fault_puthex32(contex->r12);
    fault_puts("\r\nr03: "); fault_puthex32(contex->r3);
    fault_puts("\r\nr02: "); fault_puthex32(contex->r2);
    fault_puts("\r\nr01: "); fault_puthex32(contex->r1);
    fault_puts("\r\nr00: "); fault_puthex32(contex->r0);
    fault_puts("\nhalted, IWDG reset in ~4s\r\n");

    /* 死循环：不喂狗，等IWDG超时复位（SysTick/PendSV优先级低于HardFault，
       调度器不会再运行，复位是唯一出口） */
    while (1)
    {
    }
}
