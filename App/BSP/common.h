/************************************************************************************************/
/**
* @file               common.h
* @author             MCU Ecosystem Development Team
* @brief              COMMON头文件：系统时钟与独立看门狗初始化。
*                     外设相关的初始化函数按需在本文件/本实现里追加。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef COMMON_H
#define COMMON_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "std.h"

/*-------------------------------------------functions------------------------------------------*/

void system_clock_config(void);                                /* 系统时钟 RCH 48MHz */
void iwdg_init(void);                                          /* 独立看门狗启动（约4.1s，启动后不可停） */
void pvd_init(void);                                           /* PVD 电源监测：掉电消隐/恢复（PVD_IRQHandler） */

#ifdef __cplusplus
}
#endif

#endif /* COMMON_H */
