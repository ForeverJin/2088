/************************************************************************************************/
/**
* @file               ht1620.c
* @author             2088 Project
* @brief              HT1620 控制器底层驱动实现（四线串行、只写、1/4 Duty、1/3 Bias）。
*
*                     写时序（HT1620 手册“写模式”/“命令模式”）：
*                       命令：CS 低 -> 100 + 8 bit 命令（MSB 先）+ 1 bit 无关位 -> CS 高
*                       数据：CS 低 -> 101 + 6 bit 地址（A5 先）+ N×4 bit 数据
*                              （每个地址 D0 先，地址自动递增）-> CS 高
*                     WR 上升沿锁存 DATA；半周期取 4 µs，满足 tCLK ≥ 3.34 µs（≤150 kHz）。
*
*                     U4 = HT1620（64 LQFP），U2 = LCD59020（4 COM × 28 SEG）；
*                     COM0~COM3 按顺序对应玻璃 COM1~COM4，芯片 SEG0~SEG27
*                     对应玻璃 SEG1~SEG28（SEG28~SEG31 未接）。
*
* @attention
* 新显示板（2088GTTRS485-1，2026-12-07 修订）：
*   - CS#/WR#/RD#/DATA 接 MCU PB3/PB4/PB5/PB6，CS# 低有效；
*   - RD# 本设计不读显存，固定输出高；
*   - 系统时钟为 32.768 kHz 晶振（U3 + C8/C9），HT1620 没有内部 RC 时钟选择命令；
*   - 1/3 Bias 由内部电荷泵产生 VEE = -VDD/2（CC1/CC2 外接 C6），VLCD ≈ 1.5 × VDD。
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
#include "ht1620.h"
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
#define HT1620_T_HALF_US                (4U)        /* WR 半周期，手册最小 3.34 µs */
#define HT1620_CS_SETTLE_US             (1U)        /* tSU1 / tH1 ≥ 500 ns */
#define HT1620_CS_IDLE_US               (2U)        /* 帧间 CS 高电平 ≥ tCS 500 ns */
#define HT1620_OSC_STARTUP_MS           (2U)        /* SYS EN 后等 32.768 kHz 晶振起振 */

/* HT1620 命令字（命令模式 ID = 100，8 bit 命令，MSB 先） */
#define HT1620_CMD_SYS_EN               (0x01U)
#define HT1620_CMD_LCD_ON               (0x03U)
#define HT1620_CMD_TIMER_DIS            (0x04U)
#define HT1620_CMD_WDT_DIS              (0x05U)
#define HT1620_CMD_TONE_OFF             (0x08U)
#define HT1620_CMD_IRQ_DIS              (0x80U)
#define HT1620_CMD_NORMAL               (0xE3U)
/* 1/3 Bias + 4 COM：0010-abXc，ab=10（4 COM）、c=1（1/3 Bias） */
#define HT1620_CMD_BIAS_1_3_4COM        (0x29U)

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  配置一个推挽输出引脚，并预先写入指定电平
* @param  port  GPIO 端口
* @param  pin   引脚掩码
* @param  level 初始电平
* @retval 无
*/
static void ht1620_config_output(GPIO_t *port, uint32_t pin, bool level)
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
* @brief  片选：CS# 低有效
* @param  active true=选中（帧内），false=空闲
* @retval 无
*/
static void ht1620_cs_write(bool active)
{
    if (active)
    {
        std_gpio_reset_pin(DPS_HT1620_CS_PORT, DPS_HT1620_CS_PIN);
    }
    else
    {
        std_gpio_set_pin(DPS_HT1620_CS_PORT, DPS_HT1620_CS_PIN);
    }
}

/**
* @brief  写一个位：DATA 先建立，WR 产生一个正脉冲（上升沿锁存）
* @param  bit true=1
* @retval 无
*/
static void ht1620_write_bit(bool bit)
{
    if (bit)
    {
        std_gpio_set_pin(DPS_HT1620_DATA_PORT, DPS_HT1620_DATA_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_HT1620_DATA_PORT, DPS_HT1620_DATA_PIN);
    }

    std_gpio_reset_pin(DPS_HT1620_WR_PORT, DPS_HT1620_WR_PIN);
    rt_hw_us_delay(HT1620_T_HALF_US);

    std_gpio_set_pin(DPS_HT1620_WR_PORT, DPS_HT1620_WR_PIN);
    rt_hw_us_delay(HT1620_T_HALF_US);
}

/**
* @brief  MSB 先发送若干位（命令字、模式 ID、地址用）
* @param  value 数据
* @param  bits  位数
* @retval 无
*/
static void ht1620_send_msb(uint32_t value, uint8_t bits)
{
    uint8_t i;

    for (i = bits; i > 0U; i--)
    {
        ht1620_write_bit(((value >> (i - 1U)) & 0x01U) != 0U);
    }
}

/**
* @brief  LSB 先发送若干位（显示 RAM 数据用，手册顺序 D0D1D2D3）
* @param  value 数据
* @param  bits  位数
* @retval 无
*/
static void ht1620_send_lsb(uint32_t value, uint8_t bits)
{
    uint8_t i;

    for (i = 0U; i < bits; i++)
    {
        ht1620_write_bit(((value >> i) & 0x01U) != 0U);
    }
}

/**
* @brief  发送一条 HT1620 命令（100 + 8 bit 命令 + 1 bit 无关位）
* @param  cmd 8 bit 命令字
* @retval 无
*/
static void ht1620_send_cmd(uint8_t cmd)
{
    ht1620_cs_write(true);
    rt_hw_us_delay(HT1620_CS_SETTLE_US);

    ht1620_send_msb(0x04U, 3U);         /* 模式 ID 100 */
    ht1620_send_msb(cmd, 8U);
    ht1620_write_bit(false);            /* 无关位 */

    rt_hw_us_delay(HT1620_CS_SETTLE_US);
    ht1620_cs_write(false);
    rt_hw_us_delay(HT1620_CS_IDLE_US);
}

/**
* @brief  初始化 HT1620（不点亮 LCD）
* @retval RT_EOK 成功
*/
rt_err_t ht1620_init(void)
{
    std_rcc_gpio_clk_enable(DPS_HT1620_GPIO_CLK);

    /* 先写空闲电平再切输出：CS# 无效（高）、WR 高、RD 高（不读显存）、DATA 高 */
    ht1620_config_output(DPS_HT1620_CS_PORT, DPS_HT1620_CS_PIN, true);
    ht1620_config_output(DPS_HT1620_WR_PORT, DPS_HT1620_WR_PIN, true);
    ht1620_config_output(DPS_HT1620_RD_PORT, DPS_HT1620_RD_PIN, true);
    ht1620_config_output(DPS_HT1620_DATA_PORT, DPS_HT1620_DATA_PIN, true);

    /* tRSTD ≥ 1 ms：上电/复位后先等待，再开始串行通信 */
    rt_thread_mdelay(2);

    ht1620_send_cmd(HT1620_CMD_SYS_EN);         /* 开启系统振荡器（32.768 kHz 晶振） */
    rt_thread_mdelay(HT1620_OSC_STARTUP_MS);

    ht1620_send_cmd(HT1620_CMD_BIAS_1_3_4COM);  /* 1/3 Bias、4 COM（1/4 Duty） */
    ht1620_send_cmd(HT1620_CMD_TIMER_DIS);
    ht1620_send_cmd(HT1620_CMD_WDT_DIS);
    ht1620_send_cmd(HT1620_CMD_TONE_OFF);
    ht1620_send_cmd(HT1620_CMD_IRQ_DIS);
    ht1620_send_cmd(HT1620_CMD_NORMAL);

    return RT_EOK;
}

/**
* @brief  整帧写入显示 RAM
* @param  ram 32 字节显示缓冲，索引 = 芯片 SEG 号
* @retval 无
*/
void ht1620_write_all(const uint8_t ram[HT1620_SEG_COUNT])
{
    uint8_t i;

    if (ram == RT_NULL)
    {
        return;
    }

    ht1620_cs_write(true);
    rt_hw_us_delay(HT1620_CS_SETTLE_US);

    ht1620_send_msb(0x05U, 3U);         /* 模式 ID 101 = WRITE */
    ht1620_send_msb(0x00U, 6U);         /* 起始地址 A5~A0 = 0 */

    for (i = 0U; i < HT1620_SEG_COUNT; i++)
    {
        ht1620_send_lsb((uint32_t)(ram[i] & 0x0FU), 4U);
    }

    rt_hw_us_delay(HT1620_CS_SETTLE_US);
    ht1620_cs_write(false);
    rt_hw_us_delay(HT1620_CS_IDLE_US);
}

/**
* @brief  打开 LCD 偏压发生器
* @retval 无
*/
void ht1620_display_on(void)
{
    ht1620_send_cmd(HT1620_CMD_LCD_ON);
}

#endif /* DPS_DISPLAY_LCM59020 */
