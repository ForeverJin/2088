/************************************************************************************************/
/**
* @file               bsp_rs485.h
* @author             2088 Project
* @brief              RS485 板级驱动：UART2（PA9/PA10，AF2）+ 方向脚（U8 SP3485E，DE 与 /RE 并接于 PA8）
*                     + 接收中断环形缓冲 + 半双工发送（DE 时序）。
*
*                     只做“字节搬运”，不解析帧：帧边界判定和 Modbus 协议在 app_modbus.c。
*
**************************************************************************************************
* @attention
* 方向：PA8 高电平=发送（驱动器使能、接收器关闭），低电平=接收。
* 发送必须等最后一个字节的 TC（发送完成）再拉低 PA8，否则末字节被截断。
* 接收中断只压环、记时间戳，不调用任何 RT-Thread API（线程自己轮询，见 app_modbus.c）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BSP_RS485_H
#define BSP_RS485_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <stdint.h>
#include <rtthread.h>
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
#define BSP_RS485_RX_RING_SIZE          (64U)       /* 接收环形缓冲，必须是 2 的幂 */
#define BSP_RS485_DEFAULT_BAUD          (9600U)     /* 上电默认波特率，参数加载后按 bot 覆盖 */
#define BSP_RS485_TX_TIMEOUT_MS         (5U)        /* TXE/TC 等待上限，正常远小于它 */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 RS485：方向脚 PA8（默认接收）、PA9/PA10 复用、UART2 9600-8N1、NVIC
* @retval 无
* @note   只配置硬件；从站地址/波特率/校验在 app_modbus_init() 里按 Adr/bot/Pty 应用。
*/
void bsp_rs485_init(void);

/**
* @brief  切换 RS485 方向
* @param  tx true=发送（PA8 高），false=接收（PA8 低）
* @retval 无
*/
void bsp_rs485_set_tx(bool tx);

/**
* @brief  重新配置 UART2 波特率
* @param  baudrate 波特率（8N1 不变）
* @retval true=设置成功
* @note   在 UE=0 期间写 BRR，避免改分频时丢字节；只在两帧之间调用。
*/
bool bsp_rs485_set_baud(uint32_t baudrate);

/**
* @brief  重新配置 UART2 校验位
* @param  parity 0=NONE、1=EVEN、2=ODD（8 数据位、1 停止位不变）
* @retval true=设置成功
* @note   在 UE=0 期间写 CR1，只在两帧之间调用。
*/
bool bsp_rs485_set_parity(uint8_t parity);

/**
* @brief  半双工发送一帧
* @param  buf 数据
* @param  len 字节数
* @retval 无
* @note   DE 拉高 → 逐字节等 TXE 写入 → 等 TC → DE 拉低。阻塞时间约等于帧传输时间
*         （9600 下 10 字节约 10 ms），只能在线程上下文调用。
*/
void bsp_rs485_send(const uint8_t *buf, uint16_t len);

/**
* @brief  接收环形缓冲中的字节数
* @retval uint16_t 字节数
*/
uint16_t bsp_rs485_rx_count(void);

/**
* @brief  从环形缓冲取数据
* @param  dst 目的缓冲
* @param  max 最多取多少字节
* @retval uint16_t 实际取出的字节数
*/
uint16_t bsp_rs485_rx_read(uint8_t *dst, uint16_t max);

/**
* @brief  清空接收环形缓冲（发送前、丢帧后调用）
* @retval 无
*/
void bsp_rs485_rx_reset(void);

/**
* @brief  最后一个接收字节的时间戳
* @retval rt_tick_t 节拍（ms）
*/
rt_tick_t bsp_rs485_last_rx_tick(void);

/**
* @brief  UART2 中断服务（由 UART2_IRQHandler 调用）
* @retval 无
* @note   处理 RXNE、ORE/FE/NOISE/PE；不调用内核 API。
*/
void bsp_rs485_rx_isr(void);

/**
* @brief  接收溢出计数（环形缓冲满、帧错误累计）
* @retval uint32_t 计数
*/
uint16_t bsp_rs485_rx_errors(void);

#ifdef __cplusplus
}
#endif

#endif /* BSP_RS485_H */
