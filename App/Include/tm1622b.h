/************************************************************************************************/
/**
* @file               tm1622b.h
* @author             2088 Project
* @brief              TM1622B 控制器底层驱动：CS/WR/RD/DATA 四线位操作，只写。
*
*                     本文件只负责控制器时序和显示 RAM 写入，不知道段码排布/数码管位置；
*                     LCM59020 的段码映射在 display_lcm59020.c。
*
*                     与 HT1620 的差异（新显示板 2026-12-04 修订）：
*                       - TM1622B 是 32 SEG × 8 COM，每个 SEG 占两个显示 RAM 地址：
*                           偶地址 = COM0~COM3，奇地址 = COM4~COM7；
*                         只驱动 4 COM 时按“每 SEG 一帧”写偶地址，不能从地址 0 连续写 32 字。
*                       - 没有 HT1620 的 BIAS/COM 命令（固定 1/4 Bias、1/8 Duty）。
*
*                     本驱动的 SEG 编号就是 TM1622B 的 SEG0~SEG21，与原理图
*                     “U3 SEGn -> U2 PIN(n+11)” 一一对应；段表在 display_lcm59020.c
*                     直接按这个编号书写，不做二次换算。
*                     U2 PIN5~PIN10（LCD 自己的 SEG26~SEG31、D6~D8）未接线，不驱动。
*
*                     ram 数组索引 = TM1622B SEG 号，每字节低 4 位 = COM1~COM4。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef TM1622B_H
#define TM1622B_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <rtthread.h>
#include "rtconfig.h"

#if DPS_DISPLAY_LCM59020

/*-------------------------------------------defines--------------------------------------------*/
#define TM1622B_SEG_COUNT               (22U)       /* TM1622B SEG0~SEG21 已接线 */
#define TM1622B_COM_COUNT               (4U)        /* 本设计只接 COM0~COM3 */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 TM1622B：配置 CS/WR/RD/DATA 并发送系统/工作模式命令（不点亮 LCD）
* @retval RT_EOK 成功
* @note   必须在调度器启动后调用（内部用 rt_thread_mdelay 满足上电复位延时）。
*         初始化后 LCD 仍关闭；调用方写完全部 RAM 后再调用 tm1622b_display_on()。
*/
rt_err_t tm1622b_init(void);

/**
* @brief  把 22 字节 SEG 缓冲写入 TM1622B
* @param  ram 22 字节数组，索引 = TM1622B SEG 号（0~21），每字节低 4 位对应 COM1~COM4
* @note   TM1622B 每个 SEG 占两个地址（偶地址 COM0~3、奇地址 COM4~7），
*         本设计只接 4 COM，因此每个 SEG 写偶地址 2n、单独一帧。
*/
void tm1622b_write_all(const uint8_t ram[TM1622B_SEG_COUNT]);

/**
* @brief  打开 LCD 偏压发生器（LCD ON）
* @note   建议在显示 RAM 清空并写入后再调用，避免上电瞬间显示随机内容。
*/
void tm1622b_display_on(void);

#endif /* DPS_DISPLAY_LCM59020 */

#ifdef __cplusplus
}
#endif

#endif /* TM1622B_H */
