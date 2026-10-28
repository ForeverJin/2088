/************************************************************************************************/
/**
* @file               bsp_key.h
* @author             Digital Pressure Switch Project
* @brief              四个按键驱动（SW1~SW4，PA3~PA6，按下为低），带软件消抖。
*
*                     用法：初始化后由一个每 5~10ms 运行一次的线程/周期任务调用
*                     bsp_key_scan()，业务侧用 bsp_key_is_down() 读稳定状态、
*                     用 bsp_key_pressed_event() 取一次按下事件。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BSP_KEY_H
#define BSP_KEY_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 消抖：连续 N 次采样一致才认账。扫描周期 10ms 时约 30ms，与外部 RC（约 1ms）无关 */
#define BSP_KEY_DEBOUNCE_SCANS          (3U)

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  按键编号
*/
typedef enum
{
    BSP_KEY1 = 0,               /* PA3 */
    BSP_KEY2,                   /* PA4 */
    BSP_KEY3,                   /* PA5 */
    BSP_KEY4,                   /* PA6 */
    BSP_KEY_NUM
} bsp_key_t;

/*-------------------------------------------functions------------------------------------------*/
void bsp_key_init(void);
void bsp_key_scan(void);
bool bsp_key_is_down(bsp_key_t key);
bool bsp_key_pressed_event(bsp_key_t key);

#ifdef __cplusplus
}
#endif

#endif /* BSP_KEY_H */
