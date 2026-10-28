/************************************************************************************************/
/**
* @file               bsp_gpio.h
* @author             Digital Pressure Switch Project
* @brief              离散 I/O 驱动：继电器输出、两路光耦输入、三个指示灯。
*                     引脚定义见 dps_board.h。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BSP_GPIO_H
#define BSP_GPIO_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "dps_board.h"

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  独立指示灯编号
*/
typedef enum
{
    BSP_LED2 = 0,               /* PA7 / 低电平点亮 */
    BSP_LED3,                   /* PA8 / 低电平点亮 */
    BSP_LED4,                   /* PB0 / 低电平点亮 */
    BSP_LED_NUM
} bsp_led_t;

/*-------------------------------------------functions------------------------------------------*/
void bsp_gpio_init(void);
void bsp_relay_set(bool on);
bool bsp_relay_get(void);
bool bsp_input1_active(void);
bool bsp_input2_active(void);
void bsp_led_set(bsp_led_t led, bool on);
void bsp_led_toggle(bsp_led_t led);

#ifdef __cplusplus
}
#endif

#endif /* BSP_GPIO_H */
