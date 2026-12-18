/************************************************************************************************/
/**
* @file               bl_sys.h
* @author             2088 Project
* @brief              Bootloader 毫秒时基：SysTick 1 ms 中断计数、延时与节拍读取。
*
**************************************************************************************************
* @attention
* Bootloader 不用 RT-Thread；唯一的非轮询开销是 SysTick 中断（只加 1）。
* 跳转应用前必须关掉 SysTick（main.c 的跳转流程会做）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BL_SYS_H
#define BL_SYS_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <stdint.h>

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  启动 SysTick 1 ms 节拍
* @retval 无
* @note   在 system_clock_config() 之后调用（依赖 SystemCoreClock=48 MHz）。
*/
void bl_sys_tick_init(void);

/**
* @brief  读取毫秒节拍
* @retval uint32_t 上电以来毫秒数（32 位回绕，按差值使用）
*/
uint32_t bl_tick_ms(void);

/**
* @brief  毫秒延时（轮询节拍）
* @param  ms 延时毫秒数
* @retval 无
*/
void bl_delay_ms(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* BL_SYS_H */
