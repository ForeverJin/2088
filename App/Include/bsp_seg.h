/************************************************************************************************/
/**
* @file               bsp_seg.h
* @author             Digital Pressure Switch Project
* @brief              四位数码管 LED1（SMA410564）动态扫描驱动。
*
*                     共阳位驱动（Q4~Q7 PNP）：位选低有效、段线低有效。
*                     初始化后由内部静态线程每 2ms 切换一位，整帧 8ms（125Hz），
*                     业务侧只调用 bsp_seg_show_number() / bsp_seg_show_digits() 更新内容。
*
**************************************************************************************************
* @attention
* 图纸核查项：段线无串联限流电阻；PB1（M4 位选）为 0.5mA 低驱却经 1k 驱动 Q4 基极。
* 长时间点亮前先实测电流与亮度，必要时在硬件上补充限流/换位选驱动。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BSP_SEG_H
#define BSP_SEG_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
#define BSP_SEG_BLANK_DIGIT             (0xFFU)     /* bsp_seg_show_digits 用：该位消隐 */
#define BSP_SEG_DASH_DIGIT              (0xFEU)     /* bsp_seg_show_digits 用：该位显示负号/横杠 */

/*-------------------------------------------functions------------------------------------------*/
rt_err_t bsp_seg_init(void);
void bsp_seg_clear(void);
void bsp_seg_show_number(int32_t value);
void bsp_seg_show_number_dp(int32_t value, uint8_t dp_mask);
void bsp_seg_show_number_fixed(int32_t value, uint8_t decimals);
void bsp_seg_show_number_fixed_mask(int32_t value, uint8_t decimals, uint8_t blank_mask);
void bsp_seg_show_number_fixed_edit(int32_t value, uint8_t decimals, uint8_t digit, bool blink_on);
void bsp_seg_show_digits(const uint8_t digits[4], uint8_t dp_mask);
void bsp_seg_show_text(const char text[4], uint8_t dp_mask);

#ifdef __cplusplus
}
#endif

#endif /* BSP_SEG_H */
