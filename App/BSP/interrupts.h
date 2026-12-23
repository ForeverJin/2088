/************************************************************************************************/
/**
* @file               interrupts.h
* @author             MCU Ecosystem Development Team
* @brief              中断服务程序头文件。
*                     新外设的 ISR 在这里声明，实现在 interrupts.c 里追加；
*                     PendSV/SysTick/HardFault 由 RT-Thread 端口负责，不要在此声明。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef INTERRUPTS_H
#define INTERRUPTS_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "std.h"

/*-------------------------------------------functions------------------------------------------*/
/* Cortex-M0+ 中断服务程序入口  */
void NMI_Handler(void);
void SVC_Handler(void);

/* PendSV/SysTick/HardFault 由 RT-Thread 端口提供（context_rvds.S / board.c） */

/* 外设中断服务程序入口：按需在此追加 */
void UART2_IRQHandler(void);                /* RS485 接收（bsp_rs485_rx_isr） */
void PVD_IRQHandler(void);                  /* PVD 欠压/恢复：显示消隐与恢复 */

#ifdef __cplusplus
}
#endif

#endif /* INTERRUPTS_H */
