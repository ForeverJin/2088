/************************************************************************************************/
/**
* @file               bsp_rs485.c
* @author             2088 Project
* @brief              RS485 板级驱动：UART2 + 方向脚 + 接收中断环形缓冲 + 半双工发送。
*
**************************************************************************************************
* @attention
* 新原理图把 U8 的 DE 与 /RE 短接，由 PA8 一个 GPIO 控制：
*   高电平 = 发送；低电平 = 接收。
* 上电必须先把 PA8 拉低再切输出，否则收发器可能短时驱动总线。
*
* 接收中断只做“读 DR → 压环 → 记时间戳 → 清错误标志”，不调用任何 RT-Thread API：
* 帧边界判定放在 app_modbus 线程里（最后一个字节后静默 ≥3.5 字符判一帧），
* 这样 ISR 不需要 rt_interrupt_enter/leave，也不会在中断里触发调度。
*
* 发送流程：DE 高 → 逐字节等 TXE → 全部写完等 TC → DE 低。必须等 TC，
* 否则最后一个字节还在移位寄存器里就把驱动器关了（半双工总线上表现为截断）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <rthw.h>
#include "bsp_rs485.h"

/*------------------------------------------externs---------------------------------------------*/
/* board.c 提供（覆盖内核 RT_WEAK 空实现），NOP 忙等，只能用于微秒级位操作等待 */
extern void rt_hw_us_delay(rt_uint32_t us);

/*-------------------------------------------defines--------------------------------------------*/
#define BSP_RS485_RX_MASK               (BSP_RS485_RX_RING_SIZE - 1U)

/*-------------------------------------------variables------------------------------------------*/
static volatile uint8_t s_rx_ring[BSP_RS485_RX_RING_SIZE];
static volatile uint8_t s_rx_head;                      /* 中断写 */
static volatile uint8_t s_rx_tail;                      /* 线程写 */
static volatile rt_tick_t s_rx_last_tick;               /* 最后一个字节的节拍 */
static volatile uint16_t s_rx_errors;                   /* 环形缓冲溢出 + 帧错误 */
static bool s_uart_ready;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 RS485 方向脚（PA8，推挽输出，默认接收）
* @retval 无
*/
static void bsp_rs485_init_de(void)
{
    std_gpio_init_t init;

    std_rcc_gpio_clk_enable(DPS_GPIOA_CLK);

    /* 先写低电平（接收）再切输出 */
    std_gpio_reset_pin(DPS_RS485_DE_PORT, DPS_RS485_DE_PIN);

    std_gpio_struct_init(&init);
    init.pin = DPS_RS485_DE_PIN;
    init.mode = GPIO_MODE_OUTPUT;
    init.pull = GPIO_NOPULL;
    init.output_type = GPIO_OUTPUT_PUSHPULL;
    std_gpio_init(DPS_RS485_DE_PORT, &init);
}

/**
* @brief  配置 PA9/PA10 为 UART2 复用（AF2）
* @retval 无
*/
static void bsp_rs485_init_pins(void)
{
    std_gpio_init_t init;

    std_gpio_struct_init(&init);
    init.pin = DPS_RS485_TX_PIN | DPS_RS485_RX_PIN;
    init.mode = GPIO_MODE_ALTERNATE;
    init.pull = GPIO_PULLUP;
    init.output_type = GPIO_OUTPUT_PUSHPULL;
    init.alternate = DPS_RS485_AF;
    std_gpio_init(GPIOA, &init);
}

/**
* @brief  初始化 UART2：8N1、默认波特率、接收中断 + NVIC
* @retval 无
*/
static void bsp_rs485_init_uart(void)
{
    std_uart_init_t init;

    /* UART2 挂在 APB1（SPI1 才是 APB2）；PCLK 不分频 = 48 MHz */
    std_rcc_apb1_clk_enable(DPS_RS485_UART_CLK);

    std_uart_struct_init(&init);
    init.baudrate = BSP_RS485_DEFAULT_BAUD;
    init.wordlength = UART_WORDLENGTH_8BITS;
    init.stopbits = UART_STOPBITS_1;
    init.parity = UART_PARITY_NONE;
    init.direction = UART_DIRECTION_SEND_RECEIVE;

    if (std_uart_init(DPS_RS485_UART, &init) != STD_OK)
    {
        return;
    }
    std_uart_enable(DPS_RS485_UART);

    /* 接收中断：RXNE 只开这一个；ORE/FE/NOISE/PE 在 ISR 里查询状态标志后清除 */
    std_uart_cr1_interrupt_enable(DPS_RS485_UART, UART_CR1_INTERRUPT_RXNE);

    /* SysTick 由 SysTick_Config 设为 3，UART 用 1 可抢占；ISR 只有几十条指令 */
    NVIC_SetPriority(UART2_IRQn, NVIC_PRIO_1);
    NVIC_ClearPendingIRQ(UART2_IRQn);
    NVIC_EnableIRQ(UART2_IRQn);

    s_uart_ready = true;
}

/**
* @brief  初始化 RS485（方向脚 + 引脚 + UART2 + NVIC）
* @retval 无
*/
void bsp_rs485_init(void)
{
    s_rx_head = 0U;
    s_rx_tail = 0U;
    s_rx_last_tick = 0U;
    s_rx_errors = 0U;

    bsp_rs485_init_de();
    bsp_rs485_init_pins();
    bsp_rs485_init_uart();

    if (!s_uart_ready)
    {
        rt_kprintf("!!! rs485: UART2 init failed\r\n");
    }
}

/**
* @brief  切换 RS485 方向（DE 与 /RE 并接）
* @param  tx true=发送，false=接收
* @retval 无
*/
void bsp_rs485_set_tx(bool tx)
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
* @brief  重新配置 UART2 波特率
* @param  baudrate 波特率
* @retval true=成功
* @note   关 UE 写 BRR 再开，避免改分频过程中收半个字节；两帧之间调用。
*/
bool bsp_rs485_set_baud(uint32_t baudrate)
{
    std_status_t status;

    if (!s_uart_ready || (baudrate == 0U))
    {
        return false;
    }

    std_uart_disable(DPS_RS485_UART);
    status = std_uart_baudrate_config(DPS_RS485_UART, baudrate);
    std_uart_enable(DPS_RS485_UART);

    return (status == STD_OK);
}

/**
* @brief  重新配置 UART2 校验位
* @param  parity 0=NONE、1=EVEN、2=ODD
* @retval true=成功
* @note   关 UE 改 CR1 再开；两帧之间调用。
*/
bool bsp_rs485_set_parity(uint8_t parity)
{
    uint32_t hw_parity;

    if (!s_uart_ready)
    {
        return false;
    }

    switch (parity)
    {
    case 1U: hw_parity = UART_PARITY_EVEN; break;
    case 2U: hw_parity = UART_PARITY_ODD; break;
    case 0U:
    default:
        hw_parity = UART_PARITY_NONE;
        break;
    }

    std_uart_disable(DPS_RS485_UART);
    std_uart_set_parity(DPS_RS485_UART, hw_parity);
    std_uart_enable(DPS_RS485_UART);

    return true;
}

/**
* @brief  半双工发送一帧
* @param  buf 数据
* @param  len 字节数
* @retval 无
* @note   发送前清接收环：半双工下本机自己的发送不会被收回，但总线上可能残留噪声字节。
*/
void bsp_rs485_send(const uint8_t *buf, uint16_t len)
{
    rt_tick_t start;
    uint16_t i;

    if (!s_uart_ready || (buf == RT_NULL) || (len == 0U))
    {
        return;
    }

    bsp_rs485_rx_reset();
    /* 发送期间关接收中断：半双工下接收器已由 DE 关掉，这里只是挡住总线噪声 */
    std_uart_cr1_interrupt_disable(DPS_RS485_UART, UART_CR1_INTERRUPT_RXNE);
    /* 清掉上一帧遗留的 TC，避免下面的 TC 等待立即通过、提前关掉驱动器 */
    std_uart_clear_flag(DPS_RS485_UART, UART_CLEAR_TC);
    bsp_rs485_set_tx(true);
    rt_hw_us_delay(2U);                                 /* DE 建立（SP3485 要求 ns 级） */

    for (i = 0U; i < len; i++)
    {
        start = rt_tick_get();
        while (!std_uart_get_flag(DPS_RS485_UART, UART_FLAG_TXE))
        {
            if ((rt_tick_t)(rt_tick_get() - start) > BSP_RS485_TX_TIMEOUT_MS)
            {
                break;                                  /* 硬件异常：不无限等 */
            }
        }
        std_uart_tx_write_data(DPS_RS485_UART, (uint32_t)buf[i]);
    }

    /* 等最后一个字节的停止位移出（TC），再关驱动器 */
    start = rt_tick_get();
    while (!std_uart_get_flag(DPS_RS485_UART, UART_FLAG_TC))
    {
        if ((rt_tick_t)(rt_tick_get() - start) > BSP_RS485_TX_TIMEOUT_MS)
        {
            break;
        }
    }

    bsp_rs485_set_tx(false);

    /* 恢复接收：先丢弃发送期间残留的 RXNE，再开中断 */
    if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_RXNE))
    {
        (void)std_uart_rx_read_data(DPS_RS485_UART);
    }
    std_uart_cr1_interrupt_enable(DPS_RS485_UART, UART_CR1_INTERRUPT_RXNE);
}

/**
* @brief  接收环形缓冲中的字节数
* @retval uint16_t 字节数
*/
uint16_t bsp_rs485_rx_count(void)
{
    return (uint16_t)((uint8_t)(s_rx_head - s_rx_tail) & BSP_RS485_RX_MASK);
}

/**
* @brief  从环形缓冲取数据
* @param  dst 目的缓冲
* @param  max 最多取多少字节
* @retval uint16_t 实际取出的字节数
*/
uint16_t bsp_rs485_rx_read(uint8_t *dst, uint16_t max)
{
    uint16_t count = 0U;

    if (dst == RT_NULL)
    {
        return 0U;
    }

    while ((count < max) && (s_rx_tail != s_rx_head))
    {
        dst[count] = s_rx_ring[s_rx_tail];
        s_rx_tail = (uint8_t)((s_rx_tail + 1U) & BSP_RS485_RX_MASK);
        count++;
    }

    return count;
}

/**
* @brief  清空接收环形缓冲
* @retval 无
*/
void bsp_rs485_rx_reset(void)
{
    rt_base_t level = rt_hw_interrupt_disable();

    s_rx_tail = s_rx_head;
    rt_hw_interrupt_enable(level);
}

/**
* @brief  最后一个接收字节的时间戳
* @retval rt_tick_t 节拍（ms）
*/
rt_tick_t bsp_rs485_last_rx_tick(void)
{
    return s_rx_last_tick;
}

/**
* @brief  接收错误计数
* @retval uint32_t 计数
*/
uint16_t bsp_rs485_rx_errors(void)
{
    return s_rx_errors;
}

/**
* @brief  UART2 中断服务：压环 + 清错误标志
* @retval 无
*/
void bsp_rs485_rx_isr(void)
{
    uint8_t next;

    if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_RXNE))
    {
        uint8_t data = (uint8_t)std_uart_rx_read_data(DPS_RS485_UART);

        next = (uint8_t)((s_rx_head + 1U) & BSP_RS485_RX_MASK);
        if (next == (uint8_t)s_rx_tail)
        {
            s_rx_errors++;                              /* 环满：丢弃新字节 */
        }
        else
        {
            s_rx_ring[s_rx_head] = data;
            s_rx_head = next;
        }
        s_rx_last_tick = rt_tick_get();
    }

    /* 溢出：必须先读 DR 再清 ORE，否则标志清不掉 */
    if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_ORE))
    {
        (void)std_uart_rx_read_data(DPS_RS485_UART);
        std_uart_clear_flag(DPS_RS485_UART, UART_CLEAR_ORE);
        s_rx_errors++;
    }
    if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_FE))
    {
        std_uart_clear_flag(DPS_RS485_UART, UART_CLEAR_FE);
        s_rx_errors++;
    }
    if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_NOISE))
    {
        std_uart_clear_flag(DPS_RS485_UART, UART_CLEAR_NOISE);
        s_rx_errors++;
    }
    if (std_uart_get_flag(DPS_RS485_UART, UART_FLAG_PE))
    {
        std_uart_clear_flag(DPS_RS485_UART, UART_CLEAR_PE);
        s_rx_errors++;
    }
}
