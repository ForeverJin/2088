/************************************************************************************************/
/**
* @file               ht1620.h
* @author             2088 Project
* @brief              HT1620/HT1620G 控制器底层驱动：CS/WR/DATA 三线位操作，只写。
*
*                     本文件只负责控制器时序和显示 RAM 写入，不知道段码排布/数码管位置；
*                     LCM59020 的段码映射在 display_lcm59020.c，换用其它 HT1620 玻璃时
*                     可以复用本驱动。
*
*                     显示 RAM：32 个地址（= SEG 线号），每个地址 4 bit（= COM1~COM4）；
*                     写入接口的 ram 数组每字节低 4 位有效。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef HT1620_H
#define HT1620_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <rtthread.h>
#include "rtconfig.h"

#if DPS_DISPLAY_LCM59020

/*-------------------------------------------defines--------------------------------------------*/
#define HT1620_SEG_COUNT                (32U)       /* 显示 RAM 地址数 */
#define HT1620_COM_COUNT                (4U)        /* 1/4 Duty */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 HT1620：配置引脚并发送系统/偏压/工作模式命令（不点亮 LCD）
* @retval RT_EOK 成功
* @note   必须在调度器启动后调用（内部用 rt_thread_mdelay 满足 tRSTD ≥ 1 ms）。
*         初始化后 LCD 仍关闭；调用方写完全部 RAM 后再调用 ht1620_display_on()。
*/
rt_err_t ht1620_init(void);

/**
* @brief  把 32 字节显示缓冲整帧写入 HT1620
* @param  ram 32 字节数组，每字节低 4 位对应 COM1~COM4
* @note   使用连续地址写（101 + 地址 0 + 32×4 bit）；整帧约 1.1~1.5 ms。
*/
void ht1620_write_all(const uint8_t ram[HT1620_SEG_COUNT]);

/**
* @brief  打开 LCD 偏压发生器（LCD ON）
* @note   建议在显示 RAM 清空并写入后再调用，避免上电瞬间显示随机内容。
*/
void ht1620_display_on(void);

#endif /* DPS_DISPLAY_LCM59020 */

#ifdef __cplusplus
}
#endif

#endif /* HT1620_H */
