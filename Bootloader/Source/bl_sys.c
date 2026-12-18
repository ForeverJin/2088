/************************************************************************************************/
/**
* @file               bl_sys.c
* @author             2088 Project
* @brief              Bootloader 毫秒时基实现：SysTick 1 ms 中断只递增计数。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include "bl_sys.h"
#include "std.h"

/*-------------------------------------------variables------------------------------------------*/
static volatile uint32_t s_tick_ms = 0U;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  SysTick 中断服务程序（覆盖 startup.s 中的 WEAK 默认实现）
* @retval 无
*/
void SysTick_Handler(void)
{
    s_tick_ms++;
}

/**
* @brief  启动 SysTick 1 ms 节拍
* @retval 无
*/
void bl_sys_tick_init(void)
{
    (void)SysTick_Config(SystemCoreClock / 1000U);
}

/**
* @brief  读取毫秒节拍
* @retval uint32_t 上电以来毫秒数
*/
uint32_t bl_tick_ms(void)
{
    return s_tick_ms;
}

/**
* @brief  毫秒延时（轮询节拍）
* @param  ms 延时毫秒数
* @retval 无
* @note   依赖 SysTick 中断；不要在关中断状态下调用。
*/
void bl_delay_ms(uint32_t ms)
{
    uint32_t start = s_tick_ms;

    while ((uint32_t)(s_tick_ms - start) < ms)
    {
    }
}
