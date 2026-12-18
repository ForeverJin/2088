/************************************************************************************************/
/**
* @file               board.c
* @author            2088 Project
* @brief             RT-Thread Nano 板级支持：系统时钟、SysTick 节拍、控制台输出。
*
**************************************************************************************************
* @attention
* RT-Thread Nano 内核移植适配层（Cortex-M0+）
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rthw.h>
#include <rtthread.h>
#include "common.h"
#include "dps_rtt.h"

/*------------------------------------------variables-------------------------------------------*/
static rt_uint32_t s_delay_ticks_per_us = 0U;       /* SysTick 每微秒计数（首次调用时按 SystemCoreClock 求出） */

#if defined(RT_USING_USER_MAIN) && defined(RT_USING_HEAP)
/* RT-Thread 内核堆：片上 SRAM 共 6KB，按 2KB 分配给内核堆（RT_USING_HEAP 打开后生效） */
#define RT_HEAP_SIZE    (2048)
static rt_uint8_t rt_heap[RT_HEAP_SIZE];

RT_WEAK void *rt_heap_begin_get(void)
{
    return rt_heap;
}

RT_WEAK void *rt_heap_end_get(void)
{
    return rt_heap + RT_HEAP_SIZE;
}
#endif

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  OS 节拍回调，在中断上下文中调用
* @retval 无
*/
void rt_os_tick_callback(void)
{
    rt_interrupt_enter();

    rt_tick_increase();

    rt_interrupt_leave();
}

/**
* @brief  SysTick中断服务程序（覆盖startup.s中的WEAK默认实现）
* @retval 无
*/
void SysTick_Handler(void)
{
    rt_os_tick_callback();
}

/**
* @brief  微秒级忙等延时（覆盖 kservice.c 中的 RT_WEAK 空实现）
* @param  us 延时时长（微秒）
* @retval 无
* @note   只用于 HT1620 写时序、GX1832 单总线这类需要微秒级电平保持的位操作。
*         不能用 std_delayus()：它直接改写 SysTick->LOAD/VAL，会破坏 RT-Thread 节拍。
*         用 SysTick->VAL（HCLK 计数，1 µs = 48 个计数）轮询实际流逝的计数，精度不受
*         优化等级/循环开销影响。旧实现每次调用都做一次软件除法（SystemCoreClock /
*         3000000）并按 ~3 周期/次估算空循环，48 MHz 下每次调用固定多出约 7 µs、
*         循环又多花约 2.3 倍时间：GX1832 读时隙采样点被推到下降沿后约 37 µs（要求
*         15 µs 内），总线永远读回 1。
*/
void rt_hw_us_delay(rt_uint32_t us)
{
    rt_uint32_t reload;
    rt_uint32_t period;
    rt_uint32_t remaining;

    if (us == 0U)
    {
        return;
    }

    reload = SysTick->LOAD;

    if (((SysTick->CTRL & SysTick_CTRL_ENABLE_Msk) == 0U) || (reload == 0U))
    {
        /* SysTick 未启动（正常启动流程不会走到这里）：退回保守的忙等循环 */
        volatile rt_uint32_t loops = us * (SystemCoreClock / 4000000U);

        while (loops > 0U)
        {
            loops--;
            __NOP();
        }
        return;
    }

    if (s_delay_ticks_per_us == 0U)
    {
        s_delay_ticks_per_us = SystemCoreClock / 1000000U;
        if (s_delay_ticks_per_us == 0U)
        {
            s_delay_ticks_per_us = 1U;
        }
    }

    remaining = us * s_delay_ticks_per_us;
    period = reload + 1U;

    /* 每段最多等 period-1 个计数：VAL 是递减计数器，单段内用取模差值判断流逝量，
     * 超过一整圈就拆成多段，避免回绕歧义。 */
    while (remaining > 0U)
    {
        rt_uint32_t chunk = (remaining >= period) ? (period - 1U) : remaining;
        rt_uint32_t start = SysTick->VAL;
        rt_uint32_t elapsed = 0U;

        while (elapsed < chunk)
        {
            rt_uint32_t now = SysTick->VAL;

            if (start >= now)
            {
                elapsed = start - now;
            }
            else
            {
                elapsed = period - (now - start);
            }
        }

        remaining -= chunk;
    }
}

/**
* @brief  RT-Thread板级初始化，由rtthread_startup()最先调用
* @retval 无
* @note   顺序不可随意调整：看门狗最先（后续任何初始化死等都能被复位救回），
*         然后时钟，最后 SysTick 节拍（节拍依赖 SystemCoreClock 已就绪）。
*/
void rt_hw_board_init(void)
{
    /* 独立看门狗最先启动：后续初始化（时钟切换/串口等）若死等挂死，约4.1s后复位重试 */
    iwdg_init();

    /* 配置系统时钟为RCH 48MHz */
    system_clock_config();

    /* SysTick配置为1ms节拍 */
    SysTick_Config(SystemCoreClock / RT_TICK_PER_SECOND);

    /* 组件板级初始化（INIT_BOARD_EXPORT） */
#ifdef RT_USING_COMPONENTS_INIT
    rt_components_board_init();
#endif

    /* 内核堆初始化 */
#if defined(RT_USING_USER_MAIN) && defined(RT_USING_HEAP)
    rt_system_heap_init(rt_heap_begin_get(), rt_heap_end_get());
#endif
}

#ifdef RT_USING_CONSOLE
/**
* @brief  控制台输出（仅RTT）
* @param  str 待输出字符串
* @retval 无
* @note   RTT通道0是唯一控制台；DPS_USING_RTT=0时rt_kprintf格式化后静默丢弃。
*         若板上另有空闲串口要当控制台，可在这里改成轮询发送。
*/
void rt_hw_console_output(const char *str)
{
#if DPS_USING_RTT
    (void)SEGGER_RTT_WriteString(0, str);
#else
    (void)str;                  /* 无控制台通道：丢弃 */
#endif
}
#endif /* RT_USING_CONSOLE */
