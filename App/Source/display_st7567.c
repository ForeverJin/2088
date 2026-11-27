/************************************************************************************************/
/**
* @file               display_st7567.c
* @author             2088 Project
* @brief              第二版显示后端：ZKYD-COG12864B-035 / ST7567 128×64 图形 LCD。
*
*                     实现方式：u8g2 库（csrc 最小子集，BSD-2-Clause）+ 本工程硬件 SPI2 端口。
*                       - 控制器：ST7567，1/65 Duty、1/9 Bias、4-SPI（CSB/SCK/MOSI/A0/RST）。
*                       - u8g2 使用 _1 页缓冲模式：u8g2_t + 128 B tile buffer，避免 1 KB 全屏显存。
*                       - 屏幕方向/列偏移通过 u8x8_d_st7567_enh_dg128064（x_offset=0）配置；
*                         若实物整体右移 4 列，改用 ..._enh_dg128064i（x_offset=4）。
*                       - 仅写屏，不读回；CS/A0/RST 为普通 GPIO，SCK/MOSI 为 SPI2 复用。
*
*                     SPI2 引脚（占位，待第二版原理图确认，见 dps_board.h）：
*                       PB8 = SPI2_SCK(AF0)，PB7 = SPI2_MOSI(AF0)，
*                       PB6 = CSB，PA15 = A0，PB1 = RST。
*
* @attention
* 资料冲突：模组说明写 CSB 高有效、VDD +5.0V；ST7567 手册/u8g2 为 CSB 低有效，
* VDD 绝对最大 4.0V。本文件按 ST7567 手册实现、按 3.3V 供电；若实物 CSB 带反相器，
* 把 DPS_ST7567_CS_ACTIVE_HIGH 改为 1。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <string.h>
#include <rtthread.h>
#include <rthw.h>
#include "rtconfig.h"

#if DPS_DISPLAY_ST7567

#include "display.h"
#include "display_st7567.h"
#include "dps_board.h"
#include "u8g2.h"

/*-------------------------------------------defines--------------------------------------------*/
/* CS 有效电平：0=低有效（ST7567 手册），1=高有效（实物若带反相器） */
#ifndef DPS_ST7567_CS_ACTIVE_HIGH
#define DPS_ST7567_CS_ACTIVE_HIGH       (0)
#endif

/* u8g2 的 ST7567 128×64 变体：1/9 Bias、x_offset=0；若整体偏 4 列改用 ..._enh_dg128064i */
#ifndef DPS_ST7567_U8G2_DRIVER
#define DPS_ST7567_U8G2_DRIVER          u8x8_d_st7567_enh_dg128064
#endif

#ifndef DPS_ST7567_U8G2_ROTATION
#define DPS_ST7567_U8G2_ROTATION        U8G2_R0
#endif

/* 硬件 SPI 速率：PCLK 48 MHz / 16 = 3 MHz（ST7567 4-SPI 留足余量） */
#define ST7567_SPI_PRESCALER            SPI_BAUDRATEPRESCALER_16

#define ST7567_WIDTH                    (128U)
#define ST7567_HEIGHT                   (64U)
#define ST7567_TEXT_POS_NUM             (8U)
#define ST7567_TEXT_X0                  (2U)
#define ST7567_TEXT_STEP                (15U)
#define ST7567_TEXT_Y                   (30U)
#define ST7567_UNIT_Y                   (50U)
#define ST7567_SCALE_Y                  (56U)
#define ST7567_SCALE_H                  (6U)

/*-----------------------------------------type define------------------------------------------*/
/*-------------------------------------------variables------------------------------------------*/
/* u8g2 对象与 _1 页缓冲（128 B）；整个工程只允许一个显示写者 */
static u8g2_t s_u8g2;
static uint8_t s_tile_buf[ST7567_WIDTH];

static bool     s_ready;
static char     s_text[ST7567_TEXT_POS_NUM];
static bool     s_dp[ST7567_TEXT_POS_NUM];
static display_unit_t s_unit;
static uint16_t s_icons;
static uint16_t s_scale;

/*-------------------------------------------functions------------------------------------------*/
static void st7567_clear(void);

/**
* @brief  配置一个推挽输出引脚，并预先写入指定电平
* @param  port  GPIO 端口
* @param  pin   引脚掩码
* @param  level 初始电平
* @retval 无
*/
static void st7567_config_output(GPIO_t *port, uint32_t pin, bool level)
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
* @brief  写 CSB（按 DPS_ST7567_CS_ACTIVE_HIGH 处理反相）
* @param  active true=选中
* @retval 无
*/
static void st7567_cs_write(bool active)
{
#if DPS_ST7567_CS_ACTIVE_HIGH
    if (active)
    {
        std_gpio_set_pin(DPS_ST7567_CSB_PORT, DPS_ST7567_CSB_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_ST7567_CSB_PORT, DPS_ST7567_CSB_PIN);
    }
#else
    if (active)
    {
        std_gpio_reset_pin(DPS_ST7567_CSB_PORT, DPS_ST7567_CSB_PIN);
    }
    else
    {
        std_gpio_set_pin(DPS_ST7567_CSB_PORT, DPS_ST7567_CSB_PIN);
    }
#endif
}

/**
* @brief  写 A0（0=命令，1=数据）
* @param  data true=数据
* @retval 无
*/
static void st7567_a0_write(bool data)
{
    if (data)
    {
        std_gpio_set_pin(DPS_ST7567_A0_PORT, DPS_ST7567_A0_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_ST7567_A0_PORT, DPS_ST7567_A0_PIN);
    }
}

/**
* @brief  写 RST（低有效）
* @param  high true=释放复位
* @retval 无
*/
static void st7567_rst_write(bool high)
{
    if (high)
    {
        std_gpio_set_pin(DPS_ST7567_RST_PORT, DPS_ST7567_RST_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_ST7567_RST_PORT, DPS_ST7567_RST_PIN);
    }
}

/**
* @brief  初始化 SPI2：主机、3 MHz、模式 0、8 bit、MSB first
* @retval 无
* @note   SCK/MOSI 使用 GPIO_AF0_SPI2；NSS 不接硬件脚，内部置高，片选由 PB6 软件控制。
*/
static void st7567_spi_init(void)
{
    std_gpio_init_t gpio_init;
    std_spi_init_t  spi_init;

    std_rcc_apb1_clk_enable(DPS_ST7567_SPI_CLK);

    std_gpio_struct_init(&gpio_init);
    gpio_init.mode = GPIO_MODE_ALTERNATE;
    gpio_init.pull = GPIO_NOPULL;
    gpio_init.output_type = GPIO_OUTPUT_PUSHPULL;
    gpio_init.alternate = DPS_ST7567_SPI_AF;
    gpio_init.pin = DPS_ST7567_SCK_PIN;
    std_gpio_init(DPS_ST7567_SCK_PORT, &gpio_init);
    gpio_init.pin = DPS_ST7567_MOSI_PIN;
    std_gpio_init(DPS_ST7567_MOSI_PORT, &gpio_init);

    std_spi_disable(DPS_ST7567_SPI);
    std_spi_struct_init(&spi_init);
    spi_init.mode = SPI_MODE_MASTER;
    spi_init.baud_rate_prescaler = ST7567_SPI_PRESCALER;
    spi_init.clk_polarity = SPI_POLARITY_LOW;
    spi_init.clk_phase = SPI_PHASE_1EDGE;
    spi_init.bitorder = SPI_FIRSTBIT_MSB;
    std_spi_init(DPS_ST7567_SPI, &spi_init);

    /* 不使用硬件 NSS：内部输出高，避免主机模式下的 NSS 冲突；片选走 PB6 */
    std_spi_nss_output_enable(DPS_ST7567_SPI);
    std_spi_set_nss_output(DPS_ST7567_SPI, SPI_NSS_OUTPUT_HIGH);
    std_spi_clear_flag(DPS_ST7567_SPI, (SPI_CLEAR_FLAG_OVR | SPI_CLEAR_FLAG_MMF));
    std_spi_enable(DPS_ST7567_SPI);
}

/**
* @brief  u8g2 的 GPIO/延时回调
* @note   硬件 SPI 下 SCK/MOSI 由外设驱动，这里只处理 CS/A0/RST 和延时消息。
*/
static uint8_t st7567_gpio_and_delay_cb(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr)
{
    (void)u8x8;
    (void)arg_ptr;

    switch (msg)
    {
    case U8X8_MSG_GPIO_AND_DELAY_INIT:
        std_rcc_gpio_clk_enable(DPS_GPIOA_CLK);
        std_rcc_gpio_clk_enable(DPS_GPIOB_CLK);
        st7567_config_output(DPS_ST7567_CSB_PORT, DPS_ST7567_CSB_PIN,
                             (DPS_ST7567_CS_ACTIVE_HIGH == 0));   /* CS 空闲电平 */
        st7567_config_output(DPS_ST7567_A0_PORT, DPS_ST7567_A0_PIN, false);
        st7567_config_output(DPS_ST7567_RST_PORT, DPS_ST7567_RST_PIN, true);
        break;

    case U8X8_MSG_GPIO_CS:
        st7567_cs_write(arg_int != 0U);
        break;

    case U8X8_MSG_GPIO_DC:
        st7567_a0_write(arg_int != 0U);
        break;

    case U8X8_MSG_GPIO_RESET:
        st7567_rst_write(arg_int != 0U);
        break;

    case U8X8_MSG_GPIO_SPI_CLOCK:
    case U8X8_MSG_GPIO_SPI_DATA:
        /* 硬件 SPI 不使用这两个消息 */
        break;

    case U8X8_MSG_DELAY_MILLI:
        rt_thread_mdelay((rt_int32_t)arg_int);
        break;

    case U8X8_MSG_DELAY_10MICRO:
        rt_hw_us_delay((rt_uint32_t)arg_int * 10U);
        break;

    case U8X8_MSG_DELAY_100NANO:
    case U8X8_MSG_DELAY_NANO:
        /* 硬件 SPI 的数据位时序由外设保证；这里的短延时只用于非数据路径 */
        rt_hw_us_delay(1U);
        break;

    default:
        return 0;
    }

    return 1;
}

/**
* @brief  u8g2 的字节传输回调：把 u8g2 的字节流写入 SPI2
* @note   u8x8_cad_001 负责命令/数据选择（A0），本回调只发字节。
*/
static uint8_t st7567_byte_cb(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr)
{
    uint8_t i;
    const uint8_t *data;

    (void)u8x8;

    switch (msg)
    {
    case U8X8_MSG_BYTE_INIT:
        st7567_spi_init();
        st7567_cs_write(false);
        break;

    case U8X8_MSG_BYTE_SET_DC:
        st7567_a0_write(arg_int != 0U);
        break;

    case U8X8_MSG_BYTE_START_TRANSFER:
        st7567_cs_write(true);
        break;

    case U8X8_MSG_BYTE_SEND:
        data = (const uint8_t *)arg_ptr;
        for (i = 0U; i < arg_int; i++)
        {
            while (!std_spi_get_flag(DPS_ST7567_SPI, SPI_FLAG_TXFE))
            {
            }
            std_spi_write_data(DPS_ST7567_SPI, data[i]);

            /* 等待本字节移出并读走接收寄存器，避免 OVR */
            while (!std_spi_get_flag(DPS_ST7567_SPI, SPI_FLAG_RXFNE))
            {
            }
            (void)std_spi_read_data(DPS_ST7567_SPI);
        }
        break;

    case U8X8_MSG_BYTE_END_TRANSFER:
        while (std_spi_get_flag(DPS_ST7567_SPI, SPI_FLAG_BUSY))
        {
        }
        st7567_cs_write(false);
        break;

    default:
        return 0;
    }

    return 1;
}

/**
* @brief  单位枚举转显示字符串（u8g2 5×7 字体只支持 ASCII）
* @param  unit 单位
* @retval 字符串；无单位返回空串
*/
static const char *st7567_unit_text(display_unit_t unit)
{
    switch (unit)
    {
    case DISPLAY_UNIT_MPA:      return "MPa";
    case DISPLAY_UNIT_T:        return "t";
    case DISPLAY_UNIT_C:        return "C";
    case DISPLAY_UNIT_KPA:      return "kPa";
    case DISPLAY_UNIT_MA:       return "mA";
    case DISPLAY_UNIT_PERCENT:  return "%";
    case DISPLAY_UNIT_KGF_CM2:  return "kgf/cm2";
    case DISPLAY_UNIT_MMH2O:    return "mmH2O";
    case DISPLAY_UNIT_PSI:      return "psi";
    case DISPLAY_UNIT_BAR:      return "bar";
    case DISPLAY_UNIT_MMHG:     return "mmHg";
    case DISPLAY_UNIT_NONE:
    default:                    return "";
    }
}

/**
* @brief  画一页（u8g2 的 picture loop 会对 8 页各调用一次，u8g2 自动裁剪）
* @param  u8g2 u8g2 对象
* @retval 无
*/
static void st7567_draw_page(u8g2_t *u8g2)
{
    uint8_t i;
    uint16_t fill;

    u8g2_SetDrawColor(u8g2, 1);
    u8g2_DrawFrame(u8g2, 0U, 0U, ST7567_WIDTH, ST7567_HEIGHT);

    u8g2_SetFont(u8g2, u8g2_font_5x7_tf);

    for (i = 0U; i < ST7567_TEXT_POS_NUM; i++)
    {
        u8g2_DrawGlyph(u8g2,
                       (u8g2_uint_t)(ST7567_TEXT_X0 + (i * ST7567_TEXT_STEP)),
                       ST7567_TEXT_Y,
                       (uint16_t)(uint8_t)s_text[i]);

        if (s_dp[i])
        {
            u8g2_DrawBox(u8g2,
                         (u8g2_uint_t)(ST7567_TEXT_X0 + (i * ST7567_TEXT_STEP) + 6U),
                         (u8g2_uint_t)(ST7567_TEXT_Y + 4U),
                         2U, 2U);
        }
    }

    u8g2_DrawStr(u8g2, 2U, ST7567_UNIT_Y, st7567_unit_text(s_unit));

    /* 0~1000 刻度条：外框 + 内部填充 */
    u8g2_DrawFrame(u8g2, 2U, ST7567_SCALE_Y, (ST7567_WIDTH - 4U), ST7567_SCALE_H);
    fill = (uint16_t)(((uint32_t)s_scale * (ST7567_WIDTH - 6U) + 500U) / 1000U);
    if (fill > 0U)
    {
        u8g2_DrawBox(u8g2, 3U, (u8g2_uint_t)(ST7567_SCALE_Y + 1U),
                     fill, (ST7567_SCALE_H - 2U));
    }

    /* TODO: 状态图标（警示/时钟/电池/三角）的图形版面后续再接；
     *       当前只保存 s_icons 状态，不影响字符/单位/刻度显示。 */
    (void)s_icons;
}

/**
* @brief  初始化 ST7567 后端：绑定 u8g2、发初始化序列、打开显示
* @retval RT_EOK 成功
*/
static rt_err_t st7567_init(void)
{
    u8g2_SetupDisplay(&s_u8g2, DPS_ST7567_U8G2_DRIVER, u8x8_cad_001,
                      st7567_byte_cb, st7567_gpio_and_delay_cb);
    u8g2_SetupBuffer(&s_u8g2, s_tile_buf, 1U,
                     u8g2_ll_hvline_vertical_top_lsb, DPS_ST7567_U8G2_ROTATION);
    u8g2_SetAutoPageClear(&s_u8g2, 1);

    u8g2_InitDisplay(&s_u8g2);
    u8g2_SetPowerSave(&s_u8g2, 0);

    st7567_clear();

    /* 上电先清屏，避免显示随机内容 */
    u8g2_FirstPage(&s_u8g2);
    do
    {
    } while (u8g2_NextPage(&s_u8g2));

    s_ready = true;
    return RT_EOK;
}

/**
* @brief  清空显示状态（不刷屏）
* @retval 无
*/
static void st7567_clear(void)
{
    memset(s_text, ' ', sizeof(s_text));
    memset(s_dp, 0, sizeof(s_dp));
    s_unit = DISPLAY_UNIT_NONE;
    s_icons = 0U;
    s_scale = 0U;
}

/**
* @brief  把当前状态整屏刷到 ST7567
* @retval 无
*/
static void st7567_flush(void)
{
    if (!s_ready)
    {
        return;
    }

    u8g2_FirstPage(&s_u8g2);
    do
    {
        st7567_draw_page(&s_u8g2);
    } while (u8g2_NextPage(&s_u8g2));
}

/**
* @brief  在指定逻辑字符位显示一个字符
* @param  pos 0~7
* @param  ch  字符（ASCII；未知字符按空格处理）
* @retval 无
*/
static void st7567_show_char(uint8_t pos, char ch)
{
    if (pos < ST7567_TEXT_POS_NUM)
    {
        s_text[pos] = ch;
    }
}

/**
* @brief  设置/清除某一位后的小数点
* @param  pos 0~7
* @param  on  true=点亮
* @retval 无
*/
static void st7567_set_decimal_point(uint8_t pos, bool on)
{
    if (pos < ST7567_TEXT_POS_NUM)
    {
        s_dp[pos] = on;
    }
}

/**
* @brief  选择单位
* @param  unit 单位
* @retval 无
*/
static void st7567_set_unit(display_unit_t unit)
{
    s_unit = unit;
}

/**
* @brief  开关状态图标（当前只保存状态，图形版面后续再接）
* @param  icon 图标编号
* @param  on   true=点亮
* @retval 无
*/
static void st7567_set_icon(display_icon_t icon, bool on)
{
    if ((uint32_t)icon < (uint32_t)DISPLAY_ICON_NUM)
    {
        if (on)
        {
            s_icons |= (uint16_t)(1U << (uint8_t)icon);
        }
        else
        {
            s_icons &= (uint16_t)~(1U << (uint8_t)icon);
        }
    }
}

/**
* @brief  设置 0~1000 刻度
* @param  permille 千分比
* @retval 无
*/
static void st7567_set_scale(uint16_t permille)
{
    s_scale = (permille > 1000U) ? 1000U : permille;
}

/**
* @brief  背光控制（当前模块只有 LED-K，未接 MCU 控制脚）
* @param  on true=点亮
* @retval 无
*/
static void st7567_set_backlight(bool on)
{
    (void)on;
}

/**
* @brief  获取内部 u8g2 对象，供后续菜单/界面绘制自定义版面
* @retval 未初始化返回 RT_NULL
*/
u8g2_t *display_st7567_get_u8g2(void)
{
    return s_ready ? &s_u8g2 : RT_NULL;
}

/*-------------------------------------------variables------------------------------------------*/
/**
* 第二版显示后端：ST7567 128×64 图形屏（u8g2）。
*/
const display_ops_t display_st7567_ops =
{
    .name = "ST7567 128x64 (u8g2)",
    .digit_count = ST7567_TEXT_POS_NUM,
    .init = st7567_init,
    .clear = st7567_clear,
    .flush = st7567_flush,
    .show_char = st7567_show_char,
    .set_decimal_point = st7567_set_decimal_point,
    .set_unit = st7567_set_unit,
    .set_icon = st7567_set_icon,
    .set_scale = st7567_set_scale,
    .set_backlight = st7567_set_backlight,
};

#endif /* DPS_DISPLAY_ST7567 */
