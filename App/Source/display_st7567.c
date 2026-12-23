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
    case DISPLAY_UNIT_KPA:      return "kPa";
    case DISPLAY_UNIT_PA:       return "Pa";
    case DISPLAY_UNIT_BAR:      return "bar";
    case DISPLAY_UNIT_MBAR:     return "mbar";
    case DISPLAY_UNIT_PSI:      return "psi";
    case DISPLAY_UNIT_MH2O:     return "mH2O";
    case DISPLAY_UNIT_MMH2O:    return "mmH2O";
    case DISPLAY_UNIT_KGF_CM2:  return "kgf/cm2";
    case DISPLAY_UNIT_M:        return "m";
    case DISPLAY_UNIT_MM:       return "mm";
    case DISPLAY_UNIT_C:        return "C";
    case DISPLAY_UNIT_MA:       return "mA";
    case DISPLAY_UNIT_PERCENT:  return "%";
    case DISPLAY_UNIT_MMHG:     return "mmHg";
    case DISPLAY_UNIT_NONE:
    default:                    return "";
    }
}

/*------------------------------------整屏界面（mockups 版面）-----------------------------------*/
/* 版面与 tools/ui_design/render_mockups.py 一致：
 *   状态栏 y=0~11，主标签 y=12，大数字 top=16/21（3 倍点阵），信息行 y=43，
 *   页脚分隔线 y=52，页脚文字 y=55，外框 128×64。 */
#define ST7567_SCREEN_W                 (128U)
#define ST7567_SCREEN_H                 (64U)

/* 大号点阵：5×7 字模，按 2/3 倍整数放大。只收录菜单大数字用到的字符：
 * 0-9、'.'、'-'、空格，以及 LOAD/PRESS/SAVED 用到的字母。 */
static const char s_big_chars[] = "0123456789.- ADELOPRSV";
static const uint8_t s_big_font[][7] =
{
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E },  /* '0' */
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },  /* '1' */
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F },  /* '2' */
    { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E },  /* '3' */
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 },  /* '4' */
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E },  /* '5' */
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E },  /* '6' */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },  /* '7' */
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E },  /* '8' */
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C },  /* '9' */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C },  /* '.' */
    { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 },  /* '-' */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* ' ' */
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },  /* 'A' */
    { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E },  /* 'D' */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F },  /* 'E' */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F },  /* 'L' */
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },  /* 'O' */
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 },  /* 'P' */
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 },  /* 'R' */
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E },  /* 'S' */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 },  /* 'V' */
};

typedef char st7567_big_font_size_check[
    ((sizeof(s_big_chars) - 1U) == (sizeof(s_big_font) / sizeof(s_big_font[0]))) ? 1 : -1];

/* 提示框图标（8×7，bit7=最左像素） */
static const uint8_t s_icon_check[7] = { 0x00, 0x01, 0x03, 0x06, 0xCC, 0x78, 0x30 };
static const uint8_t s_icon_cross[7] = { 0xC3, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0xC3 };

/**
* @brief  查大号字模
* @param  ch 字符
* @retval 7 行点阵；未收录字符返回空格
*/
static const uint8_t *st7567_big_rows(char ch)
{
    uint8_t i;

    for (i = 0U; i < (uint8_t)(sizeof(s_big_chars) - 1U); i++)
    {
        if (s_big_chars[i] == ch)
        {
            return s_big_font[i];
        }
    }

    return s_big_font[12];                  /* 空格 */
}

/**
* @brief  大号文字宽度（像素）
* @param  text  文本
* @param  scale 放大倍数（2 或 3）
* @retval 宽度；text 为空返回 0
*/
static u8g2_uint_t st7567_big_width(const char *text, uint8_t scale)
{
    u8g2_uint_t width = 0U;

    if (text == RT_NULL)
    {
        return 0U;
    }

    while (*text != '\0')
    {
        width += (*text == '.') ? (u8g2_uint_t)(2U * scale + 2U) : (u8g2_uint_t)(5U * scale + 2U);
        text++;
    }

    return (width > 0U) ? (u8g2_uint_t)(width - 2U) : 0U;
}

/**
* @brief  画大号文字（调用前设置好 draw color）
* @param  u8g2  对象
* @param  x     左上角
* @param  top   顶部
* @param  text  文本
* @param  scale 放大倍数
* @retval 无
*/
static void st7567_big_text(u8g2_t *u8g2, u8g2_uint_t x, u8g2_uint_t top,
                            const char *text, uint8_t scale)
{
    const uint8_t *rows;
    uint8_t r;
    uint8_t c;

    if (text == RT_NULL)
    {
        return;
    }

    while (*text != '\0')
    {
        if (*text == '.')
        {
            u8g2_DrawBox(u8g2, x, (u8g2_uint_t)(top + 5U * scale),
                         (u8g2_uint_t)(2U * scale), (u8g2_uint_t)(2U * scale));
            x += (u8g2_uint_t)(2U * scale + 2U);
        }
        else
        {
            rows = st7567_big_rows(*text);
            for (r = 0U; r < 7U; r++)
            {
                for (c = 0U; c < 5U; c++)
                {
                    if ((rows[r] & (uint8_t)(0x10U >> c)) != 0U)
                    {
                        u8g2_DrawBox(u8g2, x + (u8g2_uint_t)(c * scale),
                                     top + (u8g2_uint_t)(r * scale), scale, scale);
                    }
                }
            }
            x += (u8g2_uint_t)(5U * scale + 2U);
        }
        text++;
    }
}

/**
* @brief  小号文字宽度
*/
static u8g2_uint_t st7567_small_width(u8g2_t *u8g2, const char *text)
{
    if (text == RT_NULL)
    {
        return 0U;
    }

    u8g2_SetFont(u8g2, u8g2_font_5x7_tf);
    return u8g2_GetStrWidth(u8g2, text);
}

/**
* @brief  小号文字（top 为字符顶部，内部换算成 u8g2 基线）
*/
static void st7567_small_text(u8g2_t *u8g2, u8g2_uint_t x, u8g2_uint_t top, const char *text)
{
    if (text == RT_NULL)
    {
        return;
    }

    u8g2_SetFont(u8g2, u8g2_font_5x7_tf);
    u8g2_DrawStr(u8g2, x, (u8g2_uint_t)(top + 7U), text);
}

/**
* @brief  小号文字水平居中
*/
static void st7567_small_center(u8g2_t *u8g2, u8g2_uint_t top, const char *text)
{
    u8g2_uint_t width;

    if (text == RT_NULL)
    {
        return;
    }

    width = st7567_small_width(u8g2, text);
    st7567_small_text(u8g2, (width < ST7567_SCREEN_W) ? ((ST7567_SCREEN_W - width) / 2U) : 0U,
                      top, text);
}

/**
* @brief  小号文字右对齐（right 为右边界像素）
*/
static void st7567_small_right(u8g2_t *u8g2, u8g2_uint_t right, u8g2_uint_t top, const char *text)
{
    u8g2_uint_t width;

    if (text == RT_NULL)
    {
        return;
    }

    width = st7567_small_width(u8g2, text);
    st7567_small_text(u8g2, (right > width) ? (right - width) : 0, top, text);
}

/**
* @brief  画状态栏（左/右文本，可选反显）
*/
static void st7567_draw_status(u8g2_t *u8g2, const display_screen_t *screen)
{
    if (screen->status_inverse)
    {
        u8g2_SetDrawColor(u8g2, 1U);
        u8g2_DrawBox(u8g2, 0U, 0U, ST7567_SCREEN_W, 11U);
        u8g2_SetDrawColor(u8g2, 0U);
    }
    else
    {
        u8g2_SetDrawColor(u8g2, 1U);
        u8g2_DrawHLine(u8g2, 0U, 11U, ST7567_SCREEN_W);
    }

    st7567_small_text(u8g2, 3U, 2U, screen->status_left);
    st7567_small_right(u8g2, 125U, 2U, screen->status_right);

    u8g2_SetDrawColor(u8g2, 1U);
}

/**
* @brief  画页脚（分隔线 + 左右按键提示）
*/
static void st7567_draw_footer(u8g2_t *u8g2, const display_screen_t *screen)
{
    if ((screen->footer_left == RT_NULL) && (screen->footer_right == RT_NULL))
    {
        return;
    }

    u8g2_SetDrawColor(u8g2, 1U);
    u8g2_DrawHLine(u8g2, 0U, 52U, ST7567_SCREEN_W);
    st7567_small_text(u8g2, 3U, 55U, screen->footer_left);
    st7567_small_right(u8g2, 125U, 55U, screen->footer_right);
}

/**
* @brief  画大数字 + 小号单位（整体水平居中，单位与大数字底部对齐）
*/
static void st7567_draw_hero(u8g2_t *u8g2, const display_screen_t *screen, u8g2_uint_t top)
{
    const char *unit = st7567_unit_text(screen->unit);
    u8g2_uint_t big_w = st7567_big_width(screen->value, 3U);
    u8g2_uint_t unit_w = (unit[0] != '\0') ? st7567_small_width(u8g2, unit) : 0U;
    u8g2_uint_t total = big_w + ((unit_w > 0U) ? (unit_w + 4U) : 0U);
    u8g2_uint_t x = (total < ST7567_SCREEN_W) ? ((ST7567_SCREEN_W - total) / 2U) : 0U;

    u8g2_SetDrawColor(u8g2, 1U);
    st7567_big_text(u8g2, x, top, screen->value, 3U);

    if (unit_w > 0U)
    {
        st7567_small_text(u8g2, x + big_w + 4U, (u8g2_uint_t)(top + 14U), unit);
    }
}

/**
* @brief  画“数值 + 单位”一行小号文字（选号页用）
*/
static void st7567_draw_value_line(u8g2_t *u8g2, u8g2_uint_t top,
                                   const char *value, display_unit_t unit)
{
    const char *unit_text = st7567_unit_text(unit);
    u8g2_uint_t value_w = st7567_small_width(u8g2, value);
    u8g2_uint_t unit_w = (unit_text[0] != '\0') ? st7567_small_width(u8g2, unit_text) : 0U;
    u8g2_uint_t total = value_w + ((unit_w > 0U) ? (unit_w + 4U) : 0U);
    u8g2_uint_t x = (total < ST7567_SCREEN_W) ? ((ST7567_SCREEN_W - total) / 2U) : 0U;

    st7567_small_text(u8g2, x, top, value);

    if (unit_w > 0U)
    {
        st7567_small_text(u8g2, x + value_w + 4U, top, unit_text);
    }
}

/**
* @brief  画进度条/标尺（外框 + 内部填充）
*/
static void st7567_draw_bar(u8g2_t *u8g2, u8g2_uint_t x, u8g2_uint_t y,
                            u8g2_uint_t width, u8g2_uint_t height, uint16_t permille)
{
    u8g2_uint_t fill;

    if (permille > 1000U)
    {
        permille = 1000U;
    }

    u8g2_SetDrawColor(u8g2, 1U);
    u8g2_DrawFrame(u8g2, x, y, width, height);

    fill = (u8g2_uint_t)(((uint32_t)(width - 2U) * permille + 500U) / 1000U);
    if (fill > 0U)
    {
        u8g2_DrawBox(u8g2, x + 1U, y + 1U, fill, height - 2U);
    }
}

/**
* @brief  参数编辑页：min/max 标签 + 中间标尺
*/
static void st7567_draw_range(u8g2_t *u8g2, const display_screen_t *screen)
{
    u8g2_uint_t min_w = st7567_small_width(u8g2, screen->meta_left);
    u8g2_uint_t max_w = st7567_small_width(u8g2, screen->meta_right);
    u8g2_uint_t x0 = 3U + min_w + 3U;
    u8g2_uint_t x1 = (125U > (max_w + 3U)) ? (125U - max_w - 3U) : x0;

    st7567_small_text(u8g2, 3U, 44U, screen->meta_left);
    st7567_small_right(u8g2, 125U, 44U, screen->meta_right);

    if (x1 > (x0 + 2U))
    {
        st7567_draw_bar(u8g2, x0, 46U, x1 - x0, 5U, screen->progress);
    }
}

/**
* @brief  画进度点（已完成实心，当前空心+中心点，未做空心）
*/
static void st7567_draw_dots(u8g2_t *u8g2, uint8_t total, uint8_t done,
                             uint8_t current, u8g2_uint_t y)
{
    const u8g2_uint_t size = 6U;
    const u8g2_uint_t gap = 4U;
    u8g2_uint_t total_w;
    u8g2_uint_t x;
    uint8_t i;

    if (total == 0U)
    {
        return;
    }

    total_w = (u8g2_uint_t)total * size + (u8g2_uint_t)(total - 1U) * gap;
    x = (total_w < ST7567_SCREEN_W) ? ((ST7567_SCREEN_W - total_w) / 2U) : 0U;

    u8g2_SetDrawColor(u8g2, 1U);
    for (i = 0U; i < total; i++)
    {
        if (i < done)
        {
            u8g2_DrawBox(u8g2, x, y, size, size);
        }
        else
        {
            u8g2_DrawFrame(u8g2, x, y, size, size);
            if (i == current)
            {
                u8g2_DrawBox(u8g2, x + 2U, y + 2U, 2U, 2U);
            }
        }
        x += size + gap;
    }
}

/**
* @brief  无符号数转十进制（提示框/网格进度用）
*/
static void st7567_format_uint(char *buf, uint16_t value)
{
    char tmp[6];
    uint8_t count = 0U;

    do
    {
        tmp[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U);

    while (count > 0U)
    {
        *buf++ = tmp[--count];
    }
    *buf = '\0';
}

/**
* @brief  画“已采/总数”文本，如 6/15
*/
static void st7567_format_pair(char *buf, uint16_t first, uint16_t second)
{
    while (*buf != '\0')                    /* 调用方传空串，这里找到末尾 */
    {
        buf++;
    }

    st7567_format_uint(buf, first);
    while (*buf != '\0')
    {
        buf++;
    }
    *buf++ = '/';
    *buf = '\0';
    st7567_format_uint(buf, second);
}

/**
* @brief  温度补偿标定页：网格进度条 + 已采格数
*/
static void st7567_draw_cells(u8g2_t *u8g2, const display_screen_t *screen)
{
    char text[12] = "";
    uint16_t fill;

    u8g2_SetDrawColor(u8g2, 1U);
    u8g2_DrawFrame(u8g2, 4U, 45U, 94U, 5U);

    if (screen->cells_total > 0U)
    {
        fill = (uint16_t)(((uint32_t)92U * screen->cells_filled) / screen->cells_total);
        if (fill > 0U)
        {
            u8g2_DrawBox(u8g2, 5U, 46U, fill, 3U);
        }
    }

    st7567_format_pair(text, screen->cells_filled, screen->cells_total);
    st7567_small_text(u8g2, 102U, 44U, text);
}

/**
* @brief  选号页右侧的上下滚动箭头
*/
static void st7567_draw_scroll(u8g2_t *u8g2, u8g2_uint_t y, bool up)
{
    static const uint8_t rows[3] = { 0x04U, 0x0EU, 0x1FU };
    uint8_t r;
    uint8_t c;
    uint8_t bits;

    u8g2_SetDrawColor(u8g2, 1U);
    for (r = 0U; r < 3U; r++)
    {
        bits = up ? rows[r] : rows[2U - r];
        for (c = 0U; c < 5U; c++)
        {
            if ((bits & (uint8_t)(0x04U >> c)) != 0U)
            {
                u8g2_DrawPixel(u8g2, 119U + c, y + r);
            }
        }
    }
}

/**
* @brief  枚举编辑页：两个选项胶囊，当前项反显
*/
static void st7567_draw_options(u8g2_t *u8g2, const display_screen_t *screen)
{
    u8g2_uint_t w0;
    u8g2_uint_t w1;
    u8g2_uint_t total;
    u8g2_uint_t x;

    if ((screen->option0 == RT_NULL) || (screen->option1 == RT_NULL))
    {
        return;
    }

    w0 = st7567_small_width(u8g2, screen->option0) + 8U;
    w1 = st7567_small_width(u8g2, screen->option1) + 8U;
    total = w0 + w1 + 4U;
    x = (total < ST7567_SCREEN_W) ? ((ST7567_SCREEN_W - total) / 2U) : 0U;

    u8g2_SetDrawColor(u8g2, 1U);

    if (screen->option_active == 0U)
    {
        u8g2_DrawBox(u8g2, x, 43U, w0, 9U);
        u8g2_SetDrawColor(u8g2, 0U);
        st7567_small_text(u8g2, x + 4U, 44U, screen->option0);
        u8g2_SetDrawColor(u8g2, 1U);
        u8g2_DrawFrame(u8g2, x + w0 + 4U, 43U, w1, 9U);
        st7567_small_text(u8g2, x + w0 + 8U, 44U, screen->option1);
    }
    else
    {
        u8g2_DrawFrame(u8g2, x, 43U, w0, 9U);
        st7567_small_text(u8g2, x + 4U, 44U, screen->option0);
        u8g2_DrawBox(u8g2, x + w0 + 4U, 43U, w1, 9U);
        u8g2_SetDrawColor(u8g2, 0U);
        st7567_small_text(u8g2, x + w0 + 8U, 44U, screen->option1);
        u8g2_SetDrawColor(u8g2, 1U);
    }
}

/**
* @brief  画 8×7 图标（调用前设置颜色）
*/
static void st7567_draw_icon(u8g2_t *u8g2, u8g2_uint_t x, u8g2_uint_t y,
                             const uint8_t rows[7])
{
    uint8_t r;
    uint8_t c;

    for (r = 0U; r < 7U; r++)
    {
        for (c = 0U; c < 8U; c++)
        {
            if ((rows[r] & (uint8_t)(0x80U >> c)) != 0U)
            {
                u8g2_DrawPixel(u8g2, x + c, y + r);
            }
        }
    }
}

/**
* @brief  在版面中心叠加操作结果提示框
*/
static void st7567_draw_toast(u8g2_t *u8g2, const display_screen_t *screen)
{
    const char *title = (screen->toast_title != RT_NULL) ? screen->toast_title : "";
    const char *detail = (screen->toast_detail != RT_NULL) ? screen->toast_detail : "";
    u8g2_uint_t title_w;
    u8g2_uint_t detail_w;
    u8g2_uint_t box_w;
    u8g2_uint_t x;

    if (screen->toast_ok)
    {
        title_w = st7567_big_width(title, 2U);
        box_w = title_w + 28U;
    }
    else
    {
        title_w = st7567_small_width(u8g2, title);
        detail_w = st7567_small_width(u8g2, detail);
        box_w = ((title_w > detail_w) ? title_w : detail_w) + 28U;
    }

    if (box_w > (ST7567_SCREEN_W - 4U))
    {
        box_w = ST7567_SCREEN_W - 4U;
    }
    x = (ST7567_SCREEN_W - box_w) / 2U;

    u8g2_SetDrawColor(u8g2, 1U);
    u8g2_DrawBox(u8g2, x, 20U, box_w, 24U);

    u8g2_SetDrawColor(u8g2, 0U);
    st7567_draw_icon(u8g2, x + 6U, 28U,
                     screen->toast_ok ? s_icon_check : s_icon_cross);

    if (screen->toast_ok)
    {
        st7567_big_text(u8g2, x + 20U, 25U, title, 2U);
    }
    else
    {
        st7567_small_text(u8g2, x + 20U, 23U, title);
        st7567_small_text(u8g2, x + 20U, 33U, detail);
    }

    u8g2_SetDrawColor(u8g2, 1U);
}

/**
* @brief  按 screen->kind 绘制一屏（u8g2 的 picture loop 会按页调用）
*/
static void st7567_draw_screen(u8g2_t *u8g2, const display_screen_t *screen)
{
    u8g2_uint_t big_w;

    u8g2_SetDrawColor(u8g2, 1U);
    u8g2_DrawFrame(u8g2, 0U, 0U, ST7567_SCREEN_W, ST7567_SCREEN_H);
    st7567_draw_status(u8g2, screen);

    switch (screen->kind)
    {
    case DISPLAY_SCREEN_NORMAL:
        st7567_draw_hero(u8g2, screen, 16U);
        st7567_small_text(u8g2, 3U, 43U, screen->meta_left);
        st7567_small_right(u8g2, 125U, 43U, screen->meta_right);
        if (screen->progress != DISPLAY_PROGRESS_NONE)
        {
            st7567_draw_bar(u8g2, 2U, 53U, ST7567_SCREEN_W - 4U, 9U, screen->progress);
        }
        break;

    case DISPLAY_SCREEN_SELECT:
        if (screen->label != RT_NULL)
        {
            big_w = st7567_big_width(screen->label, 3U);
            st7567_big_text(u8g2,
                            (big_w < ST7567_SCREEN_W) ? ((ST7567_SCREEN_W - big_w) / 2U) : 0U,
                            12U, screen->label, 3U);
        }
        st7567_small_center(u8g2, 35U, screen->sub_label);
        st7567_draw_value_line(u8g2, 43U, screen->value, screen->unit);
        st7567_draw_scroll(u8g2, 16U, true);
        st7567_draw_scroll(u8g2, 28U, false);
        st7567_draw_footer(u8g2, screen);
        break;

    case DISPLAY_SCREEN_EDIT:
        st7567_small_center(u8g2, 12U, screen->label);
        st7567_draw_hero(u8g2, screen, 21U);
        st7567_draw_range(u8g2, screen);
        st7567_draw_footer(u8g2, screen);
        break;

    case DISPLAY_SCREEN_ENUM:
        st7567_small_center(u8g2, 12U, screen->label);
        if (screen->value != RT_NULL)
        {
            big_w = st7567_big_width(screen->value, 3U);
            st7567_big_text(u8g2,
                            (big_w < ST7567_SCREEN_W) ? ((ST7567_SCREEN_W - big_w) / 2U) : 0U,
                            20U, screen->value, 3U);
        }
        st7567_draw_options(u8g2, screen);
        st7567_draw_footer(u8g2, screen);
        break;

    case DISPLAY_SCREEN_COUNT:
        st7567_small_center(u8g2, 12U, screen->label);
        st7567_draw_hero(u8g2, screen, 21U);
        st7567_small_center(u8g2, 44U, screen->meta_left);
        st7567_draw_footer(u8g2, screen);
        break;

    case DISPLAY_SCREEN_POINT:
        st7567_small_center(u8g2, 12U, screen->label);
        st7567_draw_hero(u8g2, screen, 21U);
        if (screen->cells_total > 0U)
        {
            st7567_draw_cells(u8g2, screen);
        }
        else
        {
            st7567_draw_dots(u8g2, screen->dots_total, screen->dots_done,
                             screen->dots_current, 45U);
        }
        st7567_draw_footer(u8g2, screen);
        break;

    case DISPLAY_SCREEN_TEMP:
        st7567_small_center(u8g2, 12U, screen->label);
        st7567_draw_hero(u8g2, screen, 21U);
        st7567_draw_dots(u8g2, screen->dots_total, screen->dots_done,
                         screen->dots_current, 45U);
        st7567_draw_footer(u8g2, screen);
        break;

    case DISPLAY_SCREEN_PIN:
    case DISPLAY_SCREEN_ITEM:
    case DISPLAY_SCREEN_CHOICE:
        st7567_small_center(u8g2, 12U, screen->prompt);
        st7567_draw_hero(u8g2, screen, 21U);
        st7567_draw_footer(u8g2, screen);
        break;

    default:
        break;
    }

    if (screen->toast)
    {
        st7567_draw_toast(u8g2, screen);
    }
}

/**
* @brief  绘制并刷新一屏界面
*/
static void st7567_show_screen(const display_screen_t *screen)
{
    if ((!s_ready) || (screen == RT_NULL))
    {
        return;
    }

    u8g2_FirstPage(&s_u8g2);
    do
    {
        st7567_draw_screen(&s_u8g2, screen);
    } while (u8g2_NextPage(&s_u8g2));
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
    .show_screen = st7567_show_screen,
};

#endif /* DPS_DISPLAY_ST7567 */
