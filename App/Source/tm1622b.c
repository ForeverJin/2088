/************************************************************************************************/
/**
* @file               tm1622b.c
* @author             2088 Project
* @brief              TM1622B 控制器底层驱动实现（四线串行、只写、4 COM）。
*
*                     写时序（TM1622B 规格书“数据和命令模式”）：
*                       命令：CS 低 -> 100 + 8 bit 命令（MSB 先）+ 1 bit 无关位 -> CS 高
*                       数据：CS 低 -> 101 + 6 bit 地址（A5 先）+ 4 bit 数据
*                              （D0 先）-> CS 高
*                     WR 上升沿锁存 DATA；半周期取 2 µs（3.0 V 下 Tclk 最小 1.7 µs）。
*
*                     显示 RAM 映射：本设计只接 U3.COM0~COM3，每个 SEG 的 COM0~3 在
*                     偶地址 2n（n = TM1622B SEG 号），每帧写一个 SEG 的偶地址。
*
* @attention
* 新显示板（2088GTTRS485-1）U3 = TM1622B，U2 = LCD59020：
*   U3.SEG0~SEG21 -> U2 PIN11~PIN32（见原理图）；U2 PIN5~PIN10 未接线，
*   即 LCD 自己的 SEG26~SEG31（D6~D8）不可用。
*   TM1622B 没有 HT1620 的 BIAS/COM 命令（固定 1/4 Bias、1/8 Duty）；
*   RD 本设计不读显存，配置为输出高。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include "rtconfig.h"

#if DPS_DISPLAY_LCM59020

#include <rtthread.h>
#include <rthw.h>
#include "tm1622b.h"
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
#define TM1622B_T_HALF_US               (2U)        /* WR 半周期，3.0 V 下最小 1.7 µs */
#define TM1622B_CS_SETTLE_US            (1U)        /* tSU1 / tH1 ≥ 500 ns */
#define TM1622B_CS_IDLE_US              (2U)        /* 帧间 CS 高电平 ≥ 500 ns */

/* TM1622B 命令字（命令模式 ID = 100，8 bit 命令，MSB 先；无 BIAS/COM 命令） */
#define TM1622B_CMD_SYS_EN              (0x01U)
#define TM1622B_CMD_LCD_ON              (0x03U)
#define TM1622B_CMD_TIMER_DIS           (0x04U)
#define TM1622B_CMD_WDT_DIS             (0x05U)
#define TM1622B_CMD_TONE_OFF            (0x08U)
#define TM1622B_CMD_IRQ_DIS             (0x80U)
#define TM1622B_CMD_NORMAL              (0xE3U)

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  配置一个推挽输出引脚，并预先写入指定电平
* @param  port  GPIO 端口
* @param  pin   引脚掩码
* @param  level 初始电平
* @retval 无
*/
static void tm1622b_config_output(GPIO_t *port, uint32_t pin, bool level)
{
    std_gpio_init_t init;

    if (level)
    {
        std_gpio_set_pin(port, pin);
    }
    else
    {
        std_gpio_reset_pin(port, pin);
    }

    std_gpio_struct_init(&init);
    init.pin = pin;
    init.mode = GPIO_MODE_OUTPUT;
    init.pull = GPIO_NOPULL;
    init.output_type = GPIO_OUTPUT_PUSHPULL;
    std_gpio_init(port, &init);
}

/**
* @brief  片选：CS 低有效
* @param  active true=选中（帧内），false=空闲
* @retval 无
*/
static void tm1622b_cs_write(bool active)
{
    if (active)
    {
        std_gpio_reset_pin(DPS_TM1622B_CS_PORT, DPS_TM1622B_CS_PIN);
    }
    else
    {
        std_gpio_set_pin(DPS_TM1622B_CS_PORT, DPS_TM1622B_CS_PIN);
    }
}

/**
* @brief  写一个位：DATA 先建立，WR 产生一个正脉冲（上升沿锁存）
* @param  bit true=1
* @retval 无
*/
static void tm1622b_write_bit(bool bit)
{
    if (bit)
    {
        std_gpio_set_pin(DPS_TM1622B_DATA_PORT, DPS_TM1622B_DATA_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_TM1622B_DATA_PORT, DPS_TM1622B_DATA_PIN);
    }

    std_gpio_reset_pin(DPS_TM1622B_WR_PORT, DPS_TM1622B_WR_PIN);
    rt_hw_us_delay(TM1622B_T_HALF_US);

    std_gpio_set_pin(DPS_TM1622B_WR_PORT, DPS_TM1622B_WR_PIN);
    rt_hw_us_delay(TM1622B_T_HALF_US);
}

/**
* @brief  MSB 先发送若干位（命令字、模式 ID、地址用）
* @param  value 数据
* @param  bits  位数
* @retval 无
*/
static void tm1622b_send_msb(uint32_t value, uint8_t bits)
{
    uint8_t i;

    for (i = bits; i > 0U; i--)
    {
        tm1622b_write_bit(((value >> (i - 1U)) & 0x01U) != 0U);
    }
}

/**
* @brief  LSB 先发送若干位（显示 RAM 数据用，规格书顺序 D0D1D2D3）
* @param  value 数据
* @param  bits  位数
* @retval 无
*/
static void tm1622b_send_lsb(uint32_t value, uint8_t bits)
{
    uint8_t i;

    for (i = 0U; i < bits; i++)
    {
        tm1622b_write_bit(((value >> i) & 0x01U) != 0U);
    }
}

/**
* @brief  发送一条 TM1622B 命令（100 + 8 bit 命令 + 1 bit 无关位）
* @param  cmd 8 bit 命令字
* @retval 无
*/
static void tm1622b_send_cmd(uint8_t cmd)
{
    tm1622b_cs_write(true);
    rt_hw_us_delay(TM1622B_CS_SETTLE_US);

    tm1622b_send_msb(0x04U, 3U);        /* 模式 ID 100 */
    tm1622b_send_msb(cmd, 8U);
    tm1622b_write_bit(false);           /* 无关位 */

    rt_hw_us_delay(TM1622B_CS_SETTLE_US);
    tm1622b_cs_write(false);
    rt_hw_us_delay(TM1622B_CS_IDLE_US);
}

/**
* @brief  初始化 TM1622B（不点亮 LCD）
* @retval RT_EOK 成功
*/
rt_err_t tm1622b_init(void)
{
    std_rcc_gpio_clk_enable(DPS_TM1622B_GPIO_CLK);

    /* 先写空闲电平再切输出：CS 高、WR 高、RD 高（不读显存）、DATA 高 */
    tm1622b_config_output(DPS_TM1622B_CS_PORT, DPS_TM1622B_CS_PIN, true);
    tm1622b_config_output(DPS_TM1622B_WR_PORT, DPS_TM1622B_WR_PIN, true);
    tm1622b_config_output(DPS_TM1622B_RD_PORT, DPS_TM1622B_RD_PIN, true);
    tm1622b_config_output(DPS_TM1622B_DATA_PORT, DPS_TM1622B_DATA_PIN, true);

    /* 上电复位后先等待再开始串行通信（tRSTD，规格书要求 ≥1 ms） */
    rt_thread_mdelay(2);

    tm1622b_send_cmd(TM1622B_CMD_SYS_EN);       /* 开启系统振荡器（片内 RC 32K） */
    tm1622b_send_cmd(TM1622B_CMD_TIMER_DIS);
    tm1622b_send_cmd(TM1622B_CMD_WDT_DIS);
    tm1622b_send_cmd(TM1622B_CMD_TONE_OFF);
    tm1622b_send_cmd(TM1622B_CMD_IRQ_DIS);
    tm1622b_send_cmd(TM1622B_CMD_NORMAL);

    return RT_EOK;
}

/**
* @brief  把 22 字节 SEG 缓冲写入 TM1622B
* @param  ram 22 字节数组，索引 = TM1622B SEG 号（0~21），每字节低 4 位 = COM1~COM4
* @retval 无
*/
void tm1622b_write_all(const uint8_t ram[TM1622B_SEG_COUNT])
{
    uint8_t seg;
    uint32_t addr;

    if (ram == RT_NULL)
    {
        return;
    }

    for (seg = 0U; seg < TM1622B_SEG_COUNT; seg++)
    {
        /* 每个 SEG 的 COM0~COM3 在偶地址 2*seg；奇地址是未接的 COM4~COM7 */
        addr = (uint32_t)(2U * seg);

        tm1622b_cs_write(true);
        rt_hw_us_delay(TM1622B_CS_SETTLE_US);

        tm1622b_send_msb(0x05U, 3U);                    /* 模式 ID 101 = WRITE */
        tm1622b_send_msb(addr & 0x3FU, 6U);             /* A5~A0 */
        tm1622b_send_lsb((uint32_t)(ram[seg] & 0x0FU), 4U);

        rt_hw_us_delay(TM1622B_CS_SETTLE_US);
        tm1622b_cs_write(false);
        rt_hw_us_delay(TM1622B_CS_IDLE_US);
    }
}

/**
* @brief  打开 LCD 偏压发生器
* @retval 无
*/
void tm1622b_display_on(void)
{
    tm1622b_send_cmd(TM1622B_CMD_LCD_ON);
}

#endif /* DPS_DISPLAY_LCM59020 */
