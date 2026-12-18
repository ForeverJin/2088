/************************************************************************************************/
/**
* @file               gx1832.c
* @author             2088 Project
* @brief              GX1832（CT1820/GX1832G）单总线温度传感器驱动实现。
*
*                     1-Wire 位操作（DS18B20 兼容时序）：
*                       复位：拉低 600 µs -> 释放 -> 70 µs 内采样 presence（低=有器件）
*                       写 0：拉低 62 µs；写 1：拉低 2 µs 后释放，保持 60 µs
*                       读位：拉低 2 µs -> 释放 -> 10 µs 时采样 -> 总时隙 60 µs
*                     PA3 为开漏输出，写 1 即释放总线；开启内部上拉（实测该板仅靠 R23
*                     外部上拉时总线恒低，见 gx1832_init）。
*
**************************************************************************************************
* @attention
* 单字节/复位脉冲期间关中断，避免 SysTick/线程切换把时隙拉长。整次读温度约 5 ms，
* 分散在每次调用中；测量线程每 100 ms 调用一次，不影响实时性。
* 若总线无器件（例如 U6 供电未接通），复位无 presence，函数返回失败。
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
#include "gx1832.h"
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
#define GX1832_CMD_SKIP_ROM             (0xCCU)
#define GX1832_CMD_CONVERT_T            (0x44U)
#define GX1832_CMD_READ_SCRATCHPAD      (0xBEU)

#define GX1832_RESET_LOW_US             (600U)
#define GX1832_RESET_SAMPLE_US          (70U)
#define GX1832_RESET_RECOVER_US         (430U)
#define GX1832_WRITE1_LOW_US            (2U)
#define GX1832_WRITE_SLOT_US            (60U)
#define GX1832_READ_LOW_US              (2U)
#define GX1832_READ_SAMPLE_US           (8U)        /* 下降沿后 10 µs 采样，落在 15 µs 窗口内 */
#define GX1832_READ_TAIL_US             (50U)

#define GX1832_RAW_MIN                  (-880)      /* -55 °C × 16 */
#define GX1832_RAW_MAX                  (2000)      /* +125 °C × 16 */
#define GX1832_FRAME_MIN_LEN            (2U)        /* 温度 LSB/MSB，仅这两字节即可换算 */
#define GX1832_FRAME_CRC_LEN            (9U)        /* 完整 scratchpad（含 8 字节数据 + CRC） */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  释放总线（开漏输出写 1，靠外部上拉拉高）
* @retval 无
*/
static void gx1832_bus_release(void)
{
    std_gpio_set_pin(DPS_TEMP_ONEWIRE_PORT, DPS_TEMP_ONEWIRE_PIN);
}

/**
* @brief  拉低总线
* @retval 无
*/
static void gx1832_bus_low(void)
{
    std_gpio_reset_pin(DPS_TEMP_ONEWIRE_PORT, DPS_TEMP_ONEWIRE_PIN);
}

/**
* @brief  采样总线电平
* @retval true=高电平
*/
static bool gx1832_bus_read(void)
{
    return std_gpio_get_input_pin(DPS_TEMP_ONEWIRE_PORT, DPS_TEMP_ONEWIRE_PIN);
}

/**
* @brief  复位脉冲并检测 presence
* @retval true=总线有器件应答
* @note   调用者负责关中断；本函数只做时序。
*/
static bool gx1832_reset_nolock(void)
{
    bool present;

    gx1832_bus_low();
    rt_hw_us_delay(GX1832_RESET_LOW_US);

    gx1832_bus_release();
    rt_hw_us_delay(GX1832_RESET_SAMPLE_US);
    present = !gx1832_bus_read();

    rt_hw_us_delay(GX1832_RESET_RECOVER_US);

    return present;
}

/**
* @brief  写一个位（调用者负责关中断）
* @param  bit true=1
* @retval 无
*/
static void gx1832_write_bit_nolock(bool bit)
{
    gx1832_bus_low();
    rt_hw_us_delay(GX1832_WRITE1_LOW_US);

    if (bit)
    {
        gx1832_bus_release();
    }

    rt_hw_us_delay(GX1832_WRITE_SLOT_US);
    gx1832_bus_release();
    rt_hw_us_delay(GX1832_WRITE1_LOW_US);
}

/**
* @brief  读一个位（调用者负责关中断）
* @retval true=1
*/
static bool gx1832_read_bit_nolock(void)
{
    bool bit;

    gx1832_bus_low();
    rt_hw_us_delay(GX1832_READ_LOW_US);

    gx1832_bus_release();
    rt_hw_us_delay(GX1832_READ_SAMPLE_US);
    bit = gx1832_bus_read();

    rt_hw_us_delay(GX1832_READ_TAIL_US);

    return bit;
}

/**
* @brief  写一个字节（LSB 先，整个字节关中断）
* @param  data 待写字节
* @retval 无
*/
static void gx1832_write_byte(uint8_t data)
{
    rt_base_t level;
    uint8_t i;

    level = rt_hw_interrupt_disable();

    for (i = 0U; i < 8U; i++)
    {
        gx1832_write_bit_nolock((data & (uint8_t)(1U << i)) != 0U);
    }

    rt_hw_interrupt_enable(level);
}

/**
* @brief  读一个字节（LSB 先，整个字节关中断）
* @retval 读到的字节
*/
static uint8_t gx1832_read_byte(void)
{
    rt_base_t level;
    uint8_t data = 0U;
    uint8_t i;

    level = rt_hw_interrupt_disable();

    for (i = 0U; i < 8U; i++)
    {
        if (gx1832_read_bit_nolock())
        {
            data |= (uint8_t)(1U << i);
        }
    }

    rt_hw_interrupt_enable(level);

    return data;
}

/**
* @brief  Dallas/Maxim CRC8（多项式 x^8 + x^5 + x^4 + 1，反射实现 0x8C）
* @param  data 数据
* @param  len  字节数
* @retval CRC8
*/
#if GX1832_VERIFY_CRC
static uint8_t gx1832_crc8(const uint8_t *data, uint8_t len)
{
    uint8_t crc = 0U;
    uint8_t i;
    uint8_t bit;

    for (i = 0U; i < len; i++)
    {
        uint8_t in = data[i];

        for (bit = 0U; bit < 8U; bit++)
        {
            uint8_t mix = (uint8_t)((crc ^ in) & 0x01U);

            crc >>= 1;
            if (mix != 0U)
            {
                crc ^= 0x8CU;
            }
            in >>= 1;
        }
    }

    return crc;
}
#endif /* GX1832_VERIFY_CRC */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 GX1832 引脚
* @retval 无
* @note   PA3 开漏输出并开启内部上拉。2026-12-16 实测该板 NOPULL 时 PA3 恒为低
*         （R23 外部上拉未生效），开启内部上拉后总线空闲为高且 GX1832 正常应答；
*         板上有 10k 外部上拉时内部上拉并联也不影响时序。
*/
void gx1832_init(void)
{
    std_gpio_init_t gpio;

    std_rcc_gpio_clk_enable(DPS_TEMP_ONEWIRE_GPIO_CLK);

    /* 先释放总线（写 1），再切开漏输出 */
    gx1832_bus_release();

    std_gpio_struct_init(&gpio);
    gpio.pin = DPS_TEMP_ONEWIRE_PIN;
    gpio.mode = GPIO_MODE_OUTPUT;
    gpio.pull = GPIO_PULLUP;
    gpio.output_type = GPIO_OUTPUT_OPENDRAIN;
    std_gpio_init(DPS_TEMP_ONEWIRE_PORT, &gpio);

    rt_hw_us_delay(10U);
}

/**
* @brief  发起一次温度转换
* @retval true=总线有器件应答
*/
bool gx1832_start_convert(void)
{
    rt_base_t level;
    bool present;

    level = rt_hw_interrupt_disable();
    present = gx1832_reset_nolock();
    rt_hw_interrupt_enable(level);

    if (!present)
    {
        return false;
    }

    gx1832_write_byte(GX1832_CMD_SKIP_ROM);
    gx1832_write_byte(GX1832_CMD_CONVERT_T);

    return true;
}

/**
* @brief  读 scratchpad 并换算温度
* @param  t_01c 输出：温度，0.1 °C
* @retval true=成功
*/
bool gx1832_read_temp(int32_t *t_01c)
{
    uint8_t scratchpad[GX1832_FRAME_CRC_LEN];
    uint8_t read_len = GX1832_VERIFY_CRC ? GX1832_FRAME_CRC_LEN : GX1832_FRAME_MIN_LEN;
    rt_base_t level;
    bool present;
    int32_t raw;
    int32_t scaled;
    uint8_t i;

    if (t_01c == RT_NULL)
    {
        return false;
    }

    level = rt_hw_interrupt_disable();
    present = gx1832_reset_nolock();
    rt_hw_interrupt_enable(level);

    if (!present)
    {
        return false;
    }

    gx1832_write_byte(GX1832_CMD_SKIP_ROM);
    gx1832_write_byte(GX1832_CMD_READ_SCRATCHPAD);

    for (i = 0U; i < read_len; i++)
    {
        scratchpad[i] = gx1832_read_byte();
    }

#if GX1832_VERIFY_CRC
    if (gx1832_crc8(scratchpad, 8U) != scratchpad[8])
    {
        return false;
    }
#endif

    /* 总线被拉死（上拉缺失/器件无供电）时读回可能全 0 或全 FF，
     * 其中全 0 的 CRC 恰好也通过，必须在换算前剔除。 */
    {
        bool all_zero = true;
        bool all_ff = true;

        for (i = 0U; i < read_len; i++)
        {
            if (scratchpad[i] != 0x00U)
            {
                all_zero = false;
            }
            if (scratchpad[i] != 0xFFU)
            {
                all_ff = false;
            }
        }

        if (all_zero || all_ff)
        {
            return false;
        }
    }

    raw = (int32_t)(int16_t)(((uint16_t)scratchpad[1] << 8) | (uint16_t)scratchpad[0]);

    if ((raw < GX1832_RAW_MIN) || (raw > GX1832_RAW_MAX))
    {
        return false;
    }

    /* 0.0625 °C -> 0.1 °C，带符号四舍五入 */
    scaled = raw * 625;
    if (scaled >= 0)
    {
        *t_01c = (scaled + 500) / 1000;
    }
    else
    {
        *t_01c = (scaled - 500) / 1000;
    }

    return true;
}
