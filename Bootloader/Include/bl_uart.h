/************************************************************************************************/
/**
* @file               bl_uart.h
* @author             2088 Project
* @brief              Bootloader 的 RS485（UART2 半双工，轮询收发）：
*                     上电升级模式下的线缆通道，引脚与应用的 RS485 完全一致（见 dps_board.h）。
*
*                     与应用的 bsp_rs485.c 不同：不启用接收中断、不用环形缓冲，
*                     只做阻塞式单字节超时读和半双工发送，保持 Bootloader 足够小。
*
**************************************************************************************************
* @attention
* 方向脚 PA8：高=发送，低=接收；发送必须等 TC 再拉低，否则末字节被截断。
* 升级模式串口无显示、无日志，只按 bl_proto.h 的帧格式应答。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef BL_UART_H
#define BL_UART_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <stdint.h>

/*-------------------------------------------defines--------------------------------------------*/
/* 升级模式固定波特率（8N1）。上位机 tools/bl_flash.py 默认与它一致；改这里要同步工具。 */
#define BL_UART_BAUD                    (115200U)

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 RS485：方向脚 PA8、PA9/PA10 复用 AF2、UART2 = baud 8N1
* @param  baud 波特率
* @retval 无
*/
void bl_uart_init(uint32_t baud);

/**
* @brief  半双工发送一帧（DE 高 → 逐字节写 → 等 TC → DE 低）
* @param  buf 数据
* @param  len 字节数
* @retval 无
* @note   阻塞到发送完成；等待有 20 ms 超时保护。
*/
void bl_uart_send(const uint8_t *buf, uint16_t len);

/**
* @brief  带超时的单字节接收（轮询 RXNE）
* @param  out        输出字节
* @param  timeout_ms 超时毫秒（0 = 立即检查一次）
* @retval true=收到一个字节，false=超时
*/
bool bl_uart_rx_byte(uint8_t *out, uint32_t timeout_ms);

/**
* @brief  丢弃接收端残留字节（发送前/开始监听前调用）
* @retval 无
*/
void bl_uart_rx_flush(void);

#ifdef __cplusplus
}
#endif

#endif /* BL_UART_H */
