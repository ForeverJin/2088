/************************************************************************************************/
/**
* @file               main.c
* @author             Digital Pressure Switch Project
* @brief              应用主线程：启动横幅 + 复位原因 + 空闲钩子喂狗 + 一个静态线程示例。
*                     板级初始化在board.c的rt_hw_board_init()中完成
*                     （IWDG/时钟/SysTick），应用代码从这里开始。
*                     业务代码请在本文件里新增线程，或新建 app_xxx.c 并在
*                     MDK 工程与 eide.yml 两处同时登记。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "main.h"
/*-------------------------------------------defines--------------------------------------------*/
/* 示例线程参数（无堆静态线程模式：TCB+栈都是静态数组，不能用 rt_thread_create） */
#define APP_THREAD_STACK_SIZE    (384)                   /* 线程栈：含 rt_kprintf 调用深度 */
#define APP_THREAD_PRIORITY      (20)                    /* 低于主线程(默认10)，高于idle */
#define APP_THREAD_TIMESLICE     (10)
#define APP_PERIOD_MS            (1000)                  /* 示例周期：1s */
/*-------------------------------------------variables-------------------------------------------*/
static struct rt_thread app_thread;                      /* 示例线程控制块 */
static rt_uint8_t app_stack[APP_THREAD_STACK_SIZE];      /* 示例线程静态栈 */
/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  空闲线程钩子：喂独立看门狗
* @retval 无
* @note   调度器正常运转（有线程休眠让出CPU）时才会执行；
*         任何线程死循环/故障死等都会饿死idle→IWDG约4.1s后复位。
*/
static void idle_hook_feed_iwdg(void)
{
    std_iwdg_refresh();
}

/**
* @brief  示例线程入口：周期打印心跳
* @param  parameter 线程参数（未使用）
* @retval 无
* @note   DPS_USING_RTT=0 时 rt_kprintf 被静默丢弃，看不到输出属正常；
*         把 rtconfig.h 的 DPS_USING_RTT 改成 1、接上 J-Link 用 RTT Viewer
*         即可看到 "app: tick=N"。改周期/栈大小的位置见文件头 defines。
*/
static void app_thread_entry(void *parameter)
{
    uint32_t tick = 0U;

    (void)parameter;

    while (1)
    {
        tick++;
        rt_kprintf("app: tick=%u\r\n", (unsigned int)tick);
        rt_thread_mdelay(APP_PERIOD_MS);
    }
}

/**
* @brief  应用主线程入口
* @retval 无
*/
int main(void)
{
    rt_err_t err;
    uint16_t reset_flags;

    /* 注册空闲线程钩子喂狗（IWDG已在rt_hw_board_init中启动） */
    rt_thread_idle_sethook(idle_hook_feed_iwdg);

    rt_kprintf("\r\n===== CIU32F032x8 RT-Thread Nano template =====\r\n");

    /* 复位原因：IWDG标志=上次运行看门狗超时被强制复位（故障恢复的痕迹） */
    if (std_rcc_get_reset_flag(RCC_RESET_FLAG_IWDG))
    {
        rt_kprintf("!!! last reset by IWDG (watchdog timeout)\r\n");
    }
    /* 读后即清前先把全部复位标志快照下来（右规到bit0起：bit0=PVD bit1=LOCKUP
       bit3=NRST bit4=POR bit5=SW bit6=IWDG）。必须直接读RCC->CSR2：
       std_rcc_get_reset_flag返回bool（1/0），拿不到寄存器原值 */
    reset_flags = (uint16_t)((RCC->CSR2 & RCC_RESET_FLAG_ALL) >> RCC_CSR2_PVD_RSTF_POS);
    std_rcc_clear_reset_flags();
    rt_kprintf("reset flags: 0x%04X\r\n", (unsigned int)reset_flags);

    /* 创建并启动示例线程（静态线程，无堆模式） */
    err = rt_thread_init(&app_thread, "app",
                         app_thread_entry, RT_NULL,
                         app_stack, sizeof(app_stack),
                         APP_THREAD_PRIORITY, APP_THREAD_TIMESLICE);
    if (RT_EOK == err)
    {
        rt_thread_startup(&app_thread);
        rt_kprintf("app thread started, period %d ms\r\n", APP_PERIOD_MS);
    }
    else
    {
        rt_kprintf("!!! app thread init failed: %d\r\n", (int)err);
    }

    /* 主线程保活：mdelay让出CPU（idle得以喂狗），主线程不得return */
    while (1)
    {
        rt_thread_mdelay(1000);
    }
}

/*-----------------------------------------------------------------------------------------------
 * 新增线程模板（复制到本文件上方，改名字/栈大小/优先级/入口函数即可；无堆模式必须静态创建）：
 *
 *   static struct rt_thread xxx_thread;
 *   static rt_uint8_t xxx_stack[384];
 *
 *   static void xxx_thread_entry(void *parameter)
 *   {
 *       (void)parameter;
 *       while (1)
 *       {
 *           // 业务处理
 *           rt_thread_mdelay(100);
 *       }
 *   }
 *
 *   // main() 里：
 *   rt_thread_init(&xxx_thread, "xxx", xxx_thread_entry, RT_NULL,
 *                  xxx_stack, sizeof(xxx_stack), 21, 10);
 *   rt_thread_startup(&xxx_thread);
 *
 * 注意事项：
 *   1. 所有等待用 rt_thread_mdelay/rt_sem_take 等阻塞接口，不要裸自旋等标志，
 *      否则 idle 饿死 → IWDG 约4.1s复位。
 *   2. 栈大小按实际最深调用链留余量（rt_kprintf 约 90~150B 栈深）。
 *   3. 线程间共享的 __IO 标志/16位量在 M0+ 上是单指令读写，可免锁；
 *      多字段结构体请用关中断或信号量保护。
 *---------------------------------------------------------------------------------------------*/
