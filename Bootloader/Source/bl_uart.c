/************************************************************************************************/
/**
* @file               bl_uart.c
* @author             2088 Project
* @brief              Bootloader 的 RS485 轮询收发实现（UART2 + PA8 方向脚）。
*
**************************************************************************************************
* @attention
* 引脚定义沿用 App/Include/dps_board.h（DPS_RS485_*），不在这里重复写端口号。
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <stddef.h>
#include "bl_uart.h"
#include "bl_sys.h"
#include "std.h"
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
#define BL_UART_TX_TIMEOUT_MS           (20U)       /* TXE/TC 等待上限（9600 下 1 字节约 1 ms） */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  切换 RS485 方向
* @param  tx true=发送（PA8 高），false=接收（PA8 低）
* @retval 无
*/
static void bl_uart_set_tx(bool tx)
{
    if (tx)
    {
        std_gpio_set_pin(DPS_RS485_DE_PORT, DPS_RS485_DE_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_RS485_DE_PORT, DPS_RS485_DE_PIN);
    }
}

/**
* @brief  初始化方向脚与 UART2 复用引脚
* @retval 无
* @note   先拉低 PA8（接收）再切输出，避免上电瞬间误驱动总线。
*/
static void bl_uart_pins_init(void)
{
    std_gpio_init_t gpio;

    std_rcc_gpio_clk_enable(DPS_GPIOA_CLK);

    std_gpio_reset_pin(DPS_RS485_DE_PORT, DPS_RS485_DE_PIN);
    std_gpio_struct_init(&gpio);
    gpio.pin = DPS_RS485_DE_PIN;
    gpio.mode = GPIO_MODE_OUTPUT;
    gpio.pull = GPIO_NOPULL;
    gpio.output_type = GPIO_OUTPUT_PUSHPULL;
    std_gpio_init(DPS_RS485_DE_PORT, &gpio);

    std_gpio_struct_init(&gpio);
    gpio.pin = DPS_RS485_TX_PIN | DPS_RS485_RX_PIN;
    gpio.mode = GPIO_MODE_ALTERNATE;
    gpio.pull = GPIO_PULLUP;
    gpio.output_type = GPIO_OUTPUT_PUSHPULL;
    gpio.alternate = DPS_RS485_AF;
    std_gpio_init(GPIOA, &gpio);
}

/**
* @brief  初始化 RS485（UART2，轮询，无中断）
* @param  baud 波特率
* @retval 无
*/
void bl_uart_init(uint32_t baud)
{
    std_uart_init_t init;

    bl_uart_pins_init();

    std_rcc_apb1_clk_enable(DPS_RS485_UART_CLK);

    std_uart_struct_init(&init);
    init.baudrate = baud;
    init.wordlength = UART_WORDLENGTH_8BITS;
    init.stopbits = UART_STOPBITS_1;
    init.parity = UART_PARITY_NONE;
    init.direction = UART_DIRECTION_SEND_RECEIVE;
    (void)std_uart_init(DPS_RS485_UART, &init);
    std_uart_enable(DPS_RS485_UART);
}

/**
* @brief  丢弃接收端残留字节与溢出标志
* @retval 无
*/
void bl_uart_rx_flush(void)
{
    while (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_RXNE))
    {
        (void)std_uart_rx_read_data(DPS_RS485_UART);
    }
    if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_ORE))
    {
        std_uart_clear_flag(DPS_RS485_UART, UART_CLEAR_ORE);
    }
}

/**
* @brief  半双工发送一帧
* @param  buf 数据
* @param  len 字节数
* @retval 无
* @note   清 TC → DE 高 → 写字节等 TXE → 等 TC → DE 低 → 清接收残留。
*/
void bl_uart_send(const uint8_t *buf, uint16_t len)
{
    uint32_t start;
    uint16_t i;

    if ((buf == NULL) || (len == 0U))
    {
        return;
    }

    std_uart_clear_flag(DPS_RS485_UART, UART_CLEAR_TC);
    bl_uart_set_tx(true);

    for (i = 0U; i < len; i++)
    {
        start = bl_tick_ms();
        while (!std_uart_get_flag(DPS_RS485_UART, UART_FLAG_TXE))
        {
            if ((uint32_t)(bl_tick_ms() - start) > BL_UART_TX_TIMEOUT_MS)
            {
                break;
            }
        }
        std_uart_tx_write_data(DPS_RS485_UART, (uint32_t)buf[i]);
    }

    start = bl_tick_ms();
    while (!std_uart_get_flag(DPS_RS485_UART, UART_FLAG_TC))
    {
        if ((uint32_t)(bl_tick_ms() - start) > BL_UART_TX_TIMEOUT_MS)
        {
            break;
        }
    }

    bl_uart_set_tx(false);
    bl_uart_rx_flush();
}

/**
* @brief  带超时的单字节接收（轮询 RXNE）
* @param  out        输出字节
* @param  timeout_ms 超时毫秒
* @retval true=收到，false=超时
*/
bool bl_uart_rx_byte(uint8_t *out, uint32_t timeout_ms)
{
    uint32_t start = bl_tick_ms();

    for (;;)
    {
        if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_RXNE))
        {
            *out = (uint8_t)std_uart_rx_read_data(DPS_RS485_UART);
            if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_ORE))
            {
                std_uart_clear_flag(DPS_RS485_UART, UART_CLEAR_ORE);
            }
            return true;
        }
        if ((uint32_t)(bl_tick_ms() - start) >= timeout_ms)
        {
            return false;
        }
    }
}
