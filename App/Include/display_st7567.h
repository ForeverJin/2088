/************************************************************************************************/
/**
* @file               display_st7567.h
* @author             2088 Project
* @brief              第二版显示后端：ZKYD-COG12864B-035 / ST7567 128×64 图形 LCD（u8g2）。
*
*                     硬件要点（../DOC/ZKYD-COG12864B-035.md）：
*                       - 128×64 点阵，STN 正显半透，1/65 Duty、1/9 Bias，驱动 IC ST7567；
*                       - 接口 4-SPI：CSB / SCK / MOSI / A0（命令数据选择）/ RST；
*                       - 本工程用 SPI2 硬件外设（PB8=SCK、PB7=MOSI、AF0），
*                         PB6=CSB、PA15=A0、PB1=RST（占位，待第二版原理图确认）。
*
*                     显示后端内部使用 u8g2（App/u8g2/，BSD-2-Clause）的 _1 页缓冲模式，
*                     只占 u8g2_t + 128 B tile buffer，不做 1 KB 全屏显存。
*                     上层应用只包含 display.h；本文件仅供显示后端和后续自定义版面使用。
*
*                     当前 display_ops 提供两套绘制路径：
*                       - 字符/单位/刻度：display_show_char()/set_unit()/set_scale() + flush()；
*                       - 整屏界面：display_screen_show()，按 tools/ui_design/mockups 的
*                         128×64 版面绘制状态栏、大数字、标尺、进度点、提示框。
*                     状态图标（警示/时钟/电池/三角）仍只保存状态，图形版面后续再接；
*                     需要自定义绘制时可通过 display_st7567_get_u8g2() 使用 u8g2 的绘图 API。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef DISPLAY_ST7567_H
#define DISPLAY_ST7567_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "display.h"

#if DPS_DISPLAY_ST7567
#include "u8g2.h"
#endif

/*-------------------------------------------variables------------------------------------------*/
#if DPS_DISPLAY_ST7567
/**
 * 第二版显示后端 ops 表（由 display.h 的 DISPLAY_DEFAULT_OPS 选中）
 */
extern const display_ops_t display_st7567_ops;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  获取后端内部的 u8g2 对象
* @retval 初始化成功后返回句柄；未初始化/未选中该后端返回 RT_NULL
* @note   仅供应显示后端或后续菜单/界面代码使用；应用层不要包含本头文件。
*/
u8g2_t *display_st7567_get_u8g2(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* DISPLAY_ST7567_H */
