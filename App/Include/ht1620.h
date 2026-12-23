/************************************************************************************************/
/**
* @file               ht1620.h
* @author             2088 Project
* @brief              HT1620 控制器底层驱动：CS/WR/RD/DATA 四线位操作，只写。
*
*                     显示板 2088GTTRS485-1（2026-12-07 修订）U4 = HT1620（64 LQFP），
*                     U2 = LCD59020 玻璃（4 COM × 28 SEG，1/4 Duty、1/3 Bias）；
*                     芯片 SEG0~SEG27 连续对应玻璃 SEG1~SEG28，SEG28~SEG31 未接。
*                     本文件只负责控制器时序和显示 RAM 写入，不知道段码排布/数码管位置；
*                     LCM59020 的段码映射在 display_lcm59020.c。
*
*                     显示 RAM：32 个地址（= 芯片 SEG 号），每个地址 4 bit（COM0~COM3）；
*                     接口的 ram 数组每字节低 4 位有效，一次连续写完整帧。
*
* @attention
* HT1620 的 CS# 低有效（U4.52 直连 MCU PB3）；RD# 本设计只写不读，固定输出高。
* 与旧版驱动（LCM59020 模组三线、CS 高有效、无 RD）不同，本版按芯片手册实现：
*   - 4 线接口 CS#/WR#/RD#/DATA，硬件上 RD# 已接到 PB5；
*   - 初始化必须发 BIAS & COM 命令（1/3 Bias + 4 COM，即 1/4 Duty）；
*   - 系统时钟为 32.768 kHz 晶振（U3 + C8/C9），HT1620 没有内部 RC 时钟命令。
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
#define HT1620_SEG_COUNT                (32U)       /* 显示 RAM 地址数（SEG0~SEG31） */
#define HT1620_COM_COUNT                (4U)        /* 1/4 Duty */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 HT1620：配置 CS/WR/RD/DATA 并发送系统/偏压/工作模式命令（不点亮 LCD）
* @retval RT_EOK 成功
* @note   必须在调度器启动后调用（内部用 rt_thread_mdelay 满足上电复位与晶振起振延时）。
*         初始化后 LCD 仍关闭；调用方写完全部 RAM 后再调用 ht1620_display_on()。
*/
rt_err_t ht1620_init(void);

/**
* @brief  把 32 字节显示缓冲整帧写入 HT1620
* @param  ram 32 字节数组，索引 = 芯片 SEG 号，每字节低 4 位对应 COM0~COM3
* @note   使用连续地址写（101 + 地址 0 + 32×4 bit，地址自动递增），整帧约 1.1~1.8 ms。
*/
void ht1620_write_all(const uint8_t ram[HT1620_SEG_COUNT]);

/**
* @brief  整帧读回显示 RAM（READ 模式 110）
* @param  ram 输出 32 字节，索引 = 芯片 SEG 号，每字节低 4 位对应 COM0~COM3
* @note   CS 低 -> 110 + 起始地址 0（WR 移入）-> 每地址 4 位 D0 先（RD 移出，地址自增）
*         -> CS 高。读时钟 50 kHz；期间 DATA 引脚临时切成输入（内部上拉）。
*/
void ht1620_read_all(uint8_t ram[HT1620_SEG_COUNT]);

/**
* @brief  显示 RAM 读回自检：写互补图样再读回逐字节比对，结果打印到 RTT
* @retval true=通过；false=有差异
* @note   只证明“供电 + 串口 + RAM 读写”正常，不覆盖晶振和 LCD 偏压；
*         会覆盖显示 RAM，调用方需在之后重写显示内容。
*/
bool ht1620_selftest(void);

/**
* @brief  打开 LCD 偏压发生器（LCD ON）
* @note   建议在显示 RAM 清空并写入后再调用，避免上电瞬间显示随机内容。
*/
void ht1620_display_on(void);

/**
* @brief  关闭 LCD 偏压发生器（LCD OFF），停止驱动 LCD 玻璃
* @note   可在中断中调用（先拉高 CS# 复位串行接口再发命令）；关闭后显示 RAM
*         内容保留，调 ht1620_display_on() 可恢复显示（必要时先重写 RAM）。
*/
void ht1620_display_off(void);

#endif /* DPS_DISPLAY_LCM59020 */

#ifdef __cplusplus
}
#endif

#endif /* HT1620_H */
