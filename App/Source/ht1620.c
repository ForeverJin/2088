/************************************************************************************************/
/**
* @file               ht1620.c
* @author             2088 Project
* @brief              HT1620 控制器底层驱动实现（三线串行、1/4 Duty、1/3 Bias）。
*
*                     写时序（HT1620 手册“写模式”/“命令模式”）：
*                       命令：CS 低 -> 100 + 8 bit 命令（MSB 先）+ 1 bit 无关位 -> CS 高
*                       数据：CS 低 -> 101 + 6 bit 地址（A5 先）+ N×4 bit 数据
*                              （每个地址 D0 先，地址自动递增）-> CS 高
*                     WR 上升沿锁存 DATA；半周期取 4 µs，满足 tCLK ≥ 3.34 µs（≤150 kHz）。
*
* @attention
* 资料冲突处理：LCM59020 模组说明写 CS 高有效、RC 256K 时钟；HT1620 手册为 CS 低有效、
* 32.768kHz 晶振。本文件按芯片手册实现：CS 低有效、不发送时钟源命令。若实物 CS 经
* 反相器，把 HT1620_CS_ACTIVE_HIGH 改为 1；若 COM 行整体错位，核对模组 COM1~COM4 与
* HT1620 COM0~COM3 的接线顺序（在 display_lcm59020.c 的段表里调）。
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
/* CS 有效电平：0=低有效（HT1620 手册），1=高有效（模组说明，实物若带反相器时使用） */
#define HT1620_CS_ACTIVE_HIGH           (0)

#define HT1620_T_HALF_US                (4U)        /* tCLK 半周期，手册最小 3.34 µs */
#define HT1620_CS_SETTLE_US             (1U)        /* tSU1 / tH1 ≥ 500 ns */
#define HT1620_CS_IDLE_US               (2U)        /* 帧间 CS 高电平 ≥ tCS 500 ns */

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
* @brief  设置 CS 的有效/无效状态（按 HT1620_CS_ACTIVE_HIGH 翻转）
* @param  active true=选中（帧内），false=空闲
* @retval 无
*/
static void ht1620_cs_write(bool active)
{
#if HT1620_CS_ACTIVE_HIGH
    if (active)
    {
        std_gpio_set_pin(DPS_HT1620_CS_PORT, DPS_HT1620_CS_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_HT1620_CS_PORT, DPS_HT1620_CS_PIN);
    }
#else
    if (active)
    {
        std_gpio_reset_pin(DPS_HT1620_CS_PORT, DPS_HT1620_CS_PIN);
    }
    else
    {
        std_gpio_set_pin(DPS_HT1620_CS_PORT, DPS_HT1620_CS_PIN);
    }
#endif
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

    for (i = 0; i < bits; i++)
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

    /* 先写空闲电平再切输出：CS 无效（低有效时为空闲高）、WR 高、DATA 高 */
    ht1620_config_output(DPS_HT1620_CS_PORT, DPS_HT1620_CS_PIN, (HT1620_CS_ACTIVE_HIGH == 0));
    ht1620_config_output(DPS_HT1620_WR_PORT, DPS_HT1620_WR_PIN, true);
    ht1620_config_output(DPS_HT1620_DATA_PORT, DPS_HT1620_DATA_PIN, true);

    /* tRSTD ≥ 1 ms：上电/复位后先等待，再开始串行通信 */
    rt_thread_mdelay(2);

    ht1620_send_cmd(HT1620_CMD_SYS_EN);         /* 开启系统振荡器 */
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
* @param  ram 32 字节显示缓冲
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
