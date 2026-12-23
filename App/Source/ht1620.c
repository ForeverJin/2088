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
#define HT1620_T_READ_HALF_US           (10U)       /* RD 半周期：读模式 tCLK ≥ 6.67 µs、fCLK ≤ 75 kHz */
#define HT1620_CS_SETTLE_US             (1U)        /* tSU1 / tH1 ≥ 500 ns */
#define HT1620_CS_IDLE_US               (2U)        /* 帧间 CS 高电平 ≥ tCS 500 ns */
#define HT1620_OSC_STARTUP_MS           (2U)        /* SYS EN 后等 32.768 kHz 晶振起振 */

/* 模式 ID（数据模式） */
#define HT1620_ID_WRITE                 (0x05U)     /* 101 = WRITE */
#define HT1620_ID_READ                  (0x06U)     /* 110 = READ */

/* HT1620 命令字（命令模式 ID = 100，8 bit 命令，MSB 先） */
#define HT1620_CMD_SYS_EN               (0x01U)
#define HT1620_CMD_LCD_OFF              (0x02U)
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
* @brief  把 DATA 引脚切成输入（读模式下由 HT1620 驱动 DATA）
* @retval 无
* @note   开内部上拉：芯片未驱动时（没电/没选中）读到高电平而不是悬空。
*/
static void ht1620_data_input(void)
{
    std_gpio_init_t init;

    std_gpio_struct_init(&init);
    init.pin = DPS_HT1620_DATA_PIN;
    init.mode = GPIO_MODE_INPUT;
    init.pull = GPIO_PULLUP;
    std_gpio_init(DPS_HT1620_DATA_PORT, &init);
}

/**
* @brief  把 DATA 引脚恢复成推挽输出（空闲高）
* @retval 无
*/
static void ht1620_data_output(void)
{
    ht1620_config_output(DPS_HT1620_DATA_PORT, DPS_HT1620_DATA_PIN, true);
}

/**
* @brief  读一个位：RD 产生一个脉冲，在 RD 上升沿前采样 DATA
* @retval true=1
* @note   手册：RAM 数据在 RD 下降沿输出到 DATA，主控在 RD 上升沿到下一个下降沿之间读取。
*         数据从下降沿一直保持到下一个下降沿，这里在 RD 低电平末端（上升沿前）采样，
*         距下降沿已有一个半周期（10 µs），数据稳定。
*/
static bool ht1620_read_bit(void)
{
    bool bit;

    std_gpio_reset_pin(DPS_HT1620_RD_PORT, DPS_HT1620_RD_PIN);
    rt_hw_us_delay(HT1620_T_READ_HALF_US);
    bit = (std_gpio_read_input_port(DPS_HT1620_DATA_PORT) & DPS_HT1620_DATA_PIN) != 0U;
    std_gpio_set_pin(DPS_HT1620_RD_PORT, DPS_HT1620_RD_PIN);
    rt_hw_us_delay(HT1620_T_READ_HALF_US);

    return bit;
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
* @brief  先复位串行接口再发送一条命令（可在任意一帧传输中途打断时调用）
* @param  cmd 8 bit 命令字
* @retval 无
* @note   CS# 拉高 ≥ tCS 会复位 HT1620 串行接口状态机；若调用发生在 write_all
*         / send_cmd 的帧中途（CS# 仍为低），直接发命令会被当成上一帧的延续，
*         所以先补一段 CS# 高电平再发命令。
*/
static void ht1620_send_cmd_resync(uint8_t cmd)
{
    ht1620_cs_write(false);
    rt_hw_us_delay(HT1620_CS_IDLE_US);
    ht1620_send_cmd(cmd);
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

    ht1620_send_msb(HT1620_ID_WRITE, 3U);   /* 模式 ID 101 = WRITE */
    ht1620_send_msb(0x00U, 6U);             /* 起始地址 A5~A0 = 0 */

    for (i = 0U; i < HT1620_SEG_COUNT; i++)
    {
        ht1620_send_lsb((uint32_t)(ram[i] & 0x0FU), 4U);
    }

    rt_hw_us_delay(HT1620_CS_SETTLE_US);
    ht1620_cs_write(false);
    rt_hw_us_delay(HT1620_CS_IDLE_US);
}

/**
* @brief  整帧读回显示 RAM（READ 模式 110）
* @param  ram 输出 32 字节，索引 = 芯片 SEG 号，每字节低 4 位对应 COM0~COM3
* @retval 无
* @note   CS 低 -> 110 + 起始地址 0（WR 移入）-> 每地址 4 位 D0 先（RD 移出，地址自增）
*         -> CS 高 -> DATA 恢复输出。读时钟 50 kHz（手册读模式上限 75 kHz）。
*         读回期间 DATA 由 HT1620 驱动，是本函数与 write_all 在引脚方向上的唯一区别。
*/
void ht1620_read_all(uint8_t ram[HT1620_SEG_COUNT])
{
    uint8_t i;
    uint8_t bit;
    uint8_t value;

    if (ram == RT_NULL)
    {
        return;
    }

    ht1620_cs_write(true);
    rt_hw_us_delay(HT1620_CS_SETTLE_US);

    ht1620_send_msb(HT1620_ID_READ, 3U);    /* 模式 ID 110 = READ */
    ht1620_send_msb(0x00U, 6U);             /* 起始地址 A5~A0 = 0 */

    ht1620_data_input();

    for (i = 0U; i < HT1620_SEG_COUNT; i++)
    {
        value = 0U;
        for (bit = 0U; bit < 4U; bit++)
        {
            if (ht1620_read_bit())
            {
                value |= (uint8_t)(1U << bit);  /* D0 先 */
            }
        }
        ram[i] = value;
    }

    rt_hw_us_delay(HT1620_CS_SETTLE_US);
    ht1620_cs_write(false);
    rt_hw_us_delay(HT1620_CS_IDLE_US);
    ht1620_data_output();                   /* CS 高后芯片释放 DATA，再切回推挽输出 */
}

/**
* @brief  显示 RAM 读回自检：写互补图样再读回逐字节比对，结果打印到 RTT
* @retval true=两相全部一致；false=有差异（打印差异计数和前 8 个地址的读回值）
* @note   只验证“芯片供电 + 串口 + RAM 读写”，32.768 kHz 晶振与 LCD 偏压（VEE/电荷泵）
*         不在覆盖范围内：串口由 WR/RD 自己打时钟，晶振停了回读也能通过。
*         自检会覆盖显示 RAM，调用方随后必须重写显示内容。
*/
bool ht1620_selftest(void)
{
    static uint8_t s_wr[HT1620_SEG_COUNT];
    static uint8_t s_rd[HT1620_SEG_COUNT];
    uint16_t mismatch[2] = { 0U, 0U };
    uint8_t phase;
    uint8_t i;

    for (phase = 0U; phase < 2U; phase++)
    {
        for (i = 0U; i < HT1620_SEG_COUNT; i++)
        {
            /* 相邻地址交替 0xA/0x5 并在第二相互换：每一位都出现 0 和 1，也能发现地址错位 */
            s_wr[i] = (uint8_t)((((i & 1U) ^ phase) != 0U) ? 0x05U : 0x0AU);
        }

        ht1620_write_all(s_wr);
        ht1620_read_all(s_rd);

        for (i = 0U; i < HT1620_SEG_COUNT; i++)
        {
            if (s_rd[i] != s_wr[i])
            {
                mismatch[phase]++;
            }
        }
    }

    if ((mismatch[0] == 0U) && (mismatch[1] == 0U))
    {
        rt_kprintf("ht1620 selftest: PASS\r\n");
        return true;
    }

    rt_kprintf("!!! ht1620 selftest: FAIL (p1=%u p2=%u)\r\n",
               (unsigned int)mismatch[0], (unsigned int)mismatch[1]);

    /* 第二相前 8 个地址的读回值：F=总线被上拉拉高（芯片没驱动/没响应），0=拉低，其它=位序/时序错 */
    rt_kprintf("ht1620 rd:");
    for (i = 0U; (i < 8U) && (i < HT1620_SEG_COUNT); i++)
    {
        rt_kprintf(" %X", (unsigned int)s_rd[i]);
    }
    rt_kprintf("\r\n");

    return false;
}

/**
* @brief  打开 LCD 偏压发生器
* @retval 无
*/
void ht1620_display_on(void)
{
    ht1620_send_cmd_resync(HT1620_CMD_LCD_ON);
}

/**
* @brief  关闭 LCD 偏压发生器（LCD OFF），停止驱动 LCD 玻璃
* @retval 无
* @note   用于掉电前紧急消隐：PVD 中断里调用，关掉偏压后 SEG/COM 不再驱动玻璃，
*         避免 VDD 跌落过程中 HT1620/MCU 在欠压区输出随机电平造成花屏。
*         SYS_EN 保持运行，VDD 恢复后再调 ht1620_display_on() 即可恢复显示。
*/
void ht1620_display_off(void)
{
    ht1620_send_cmd_resync(HT1620_CMD_LCD_OFF);
}

#endif /* DPS_DISPLAY_LCM59020 */
