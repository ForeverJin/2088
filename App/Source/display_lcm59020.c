/************************************************************************************************/
/**
* @file               display_lcm59020.c
* @author             2088 Project
* @brief              屏幕 A 显示后端：LCM59020 段码 LCD（HT1620）实现。
*
*                     本层只处理“面板语义”：段码表、数码管字符、单位/图标/刻度到 S/X 段的
*                     映射，以及整屏界面的段码排版（lcm59020_show_screen：从屏幕无关的
*                     display_screen_t 里按版面类型取主值或短标记排到 D1~D5）；CS/WR/RD/DATA 时序和显示 RAM 写入由 ht1620.c 负责。
*
*                     段表按显示板 2088GTTRS485-1（2026-12-07 修订）建立：
*                       U4 SEG0~SEG27  -> U2 PIN5~PIN32（玻璃 SEG1~SEG28，连续直连）
*                       U4 SEG28~SEG31 -> 悬空
*                     即玻璃 SEGn 用芯片 SEG(n-1)，SEG9 不再断档。
*                     数组索引直接写 HT1620 SEG 号（0~27），bit0~bit3 = COM0~COM3。
*
*                     玻璃 32 脚全部接线：D1~D8（5 大 + 3 小）、S1~S34、X1~X21 均可用；
*                     通用显示字段只用 D1~D5（LCM59020_TEXT_DIGITS），D6~D8 由面板级
*                     接口 lcm59020_show_char()/lcm59020_set_bit() 直接访问。
*
* @attention
* 新板 U4 = HT1620（CS# 低有效、四线含 RD#、1/3 Bias + 4 COM），不再是 TM1622B；
* 时序与命令见 ht1620.c。COM1~COM4 按顺序对应 HT1620 COM0~COM3，上板整行错位时
* 先核对接线再调段表。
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

#include <string.h>
#include <rtthread.h>
#include "display_lcm59020.h"
#include "ht1620.h"
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
/* SYS_EN 后到 LCD ON 的等待：32.768 kHz 晶振起振慢（实测约 2 s），起振前开 LCD 会花屏。
 * 非阻塞：初始化只记节拍并清显存，LCD ON 与背光由 lcm59020_service()（菜单线程 10 ms 周期）延时完成。 */
#define LCM59020_OSC_STABLE_MS          (3000U)

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  一个显示点：SEG 地址 + COM 位
*/
typedef struct
{
    uint8_t seg;
    uint8_t com;
} lcm59020_bit_t;

#define LCD_BIT(seg, com)               { (uint8_t)(seg), (uint8_t)(com) }

/*-------------------------------------------variables------------------------------------------*/
/* 影子 RAM：索引 = HT1620 SEG 号（0~31），bit0~bit3 = COM0~COM3 */
static uint8_t s_lcd_ram[LCM59020_SEG_COUNT];

/* 背光目标状态（掉电消隐时硬件关断，恢复时按此状态还原） */
static bool s_backlight_on = true;

/* 上电非阻塞开屏状态：s_lcd_on_pending=等待晶振稳定，s_osc_tick=开始计时节拍 */
static volatile bool s_lcd_on_pending = false;
static volatile bool s_power_low = false;
static volatile rt_tick_t s_osc_tick = 0;

/**
* 数码管段表：行=D1~D8，列=A~G。
* 索引为 HT1620 SEG 号，来自原理图接线 + LCD 说明第 6 节 PIN 表（真值表原表）：
*   D1: PIN22/23 -> 芯片 SEG17/18；D2: PIN20/21 -> SEG15/16；……
*   真值表行标 COM1~COM4 对应芯片 bit0~bit3（PIN1~PIN4=COM1~COM4 接 U4 COM0~COM3）。
*   D6~D8 在 U2 PIN5~PIN10（芯片 SEG0~SEG5），A~D 段的 COM 顺序与 D1~D5 相反，
*   以真值表为准（例：D6 的 A 段在玻璃 SEG2/COM1，即芯片 SEG1/bit0；D1 的 A 段在玻璃 SEG18/COM4，即芯片 SEG17/bit3）。
*   2026-12-15：此前按“真值表右半镜像印刷”的误解把 COM 行倒置（COM1↔COM4、COM2↔COM3），
*   上板实测玻璃按原表（芯片 SEG7 的 COM0 点亮 PIN12 的 S30 psi），本表已按原表把 COM 位翻回。
*/
static const lcm59020_bit_t s_digit_map[][7] =
{
    /* D1 */ { LCD_BIT(17, 3), LCD_BIT(17, 2), LCD_BIT(17, 1), LCD_BIT(17, 0),
               LCD_BIT(18, 1), LCD_BIT(18, 3), LCD_BIT(18, 2) },
    /* D2 */ { LCD_BIT(15, 3), LCD_BIT(15, 2), LCD_BIT(15, 1), LCD_BIT(15, 0),
               LCD_BIT(16, 1), LCD_BIT(16, 3), LCD_BIT(16, 2) },
    /* D3 */ { LCD_BIT(13, 3), LCD_BIT(13, 2), LCD_BIT(13, 1), LCD_BIT(13, 0),
               LCD_BIT(14, 1), LCD_BIT(14, 3), LCD_BIT(14, 2) },
    /* D4 */ { LCD_BIT(11, 3), LCD_BIT(11, 2), LCD_BIT(11, 1), LCD_BIT(11, 0),
               LCD_BIT(12, 1), LCD_BIT(12, 3), LCD_BIT(12, 2) },
    /* D5 */ { LCD_BIT(9, 3),  LCD_BIT(9, 2),  LCD_BIT(9, 1),  LCD_BIT(9, 0),
               LCD_BIT(10, 1), LCD_BIT(10, 3), LCD_BIT(10, 2) },
    /* D6 */ { LCD_BIT(1, 0),  LCD_BIT(1, 1),  LCD_BIT(1, 2),  LCD_BIT(1, 3),
               LCD_BIT(0, 3),  LCD_BIT(0, 1),  LCD_BIT(0, 2) },
    /* D7 */ { LCD_BIT(3, 0),  LCD_BIT(3, 1),  LCD_BIT(3, 2),  LCD_BIT(3, 3),
               LCD_BIT(2, 3),  LCD_BIT(2, 1),  LCD_BIT(2, 2) },
    /* D8 */ { LCD_BIT(5, 0),  LCD_BIT(5, 1),  LCD_BIT(5, 2),  LCD_BIT(5, 3),
               LCD_BIT(4, 3),  LCD_BIT(4, 1),  LCD_BIT(4, 2) },
};

/* 行数必须与 LCM59020_DIGIT_COUNT 一致，漏填时编译失败（而不是静默补 0） */
typedef char lcm59020_digit_map_size_check[
    (sizeof(s_digit_map) / sizeof(s_digit_map[0]) == (uint32_t)LCM59020_DIGIT_COUNT) ? 1 : -1];

/**
* 特殊符号表：顺序必须与 lcm59020_symbol_t 一致（X1~X21，S1~S34）。
* 索引为 HT1620 SEG 号（0~27），每个单元来自 LCD 说明第 6 节对应 PIN 的内容：
*   例：X1 在 PIN30 COM2 -> 芯片 SEG25 的 bit1；S25 在 PIN11 COM4 -> SEG6 的 bit3；
*       S23 在 PIN5 COM1 -> SEG0 的 bit0；S30（psi）在 PIN12 COM1 -> SEG7 的 bit0。
*/
static const lcm59020_bit_t s_symbol_map[] =
{
    /* X1  */ LCD_BIT(25, 1),  /* X2  */ LCD_BIT(25, 0),
    /* X3  */ LCD_BIT(24, 0),  /* X4  */ LCD_BIT(24, 1),
    /* X5  */ LCD_BIT(24, 2),  /* X6  */ LCD_BIT(24, 3),
    /* X7  */ LCD_BIT(23, 3),  /* X8  */ LCD_BIT(23, 2),
    /* X9  */ LCD_BIT(23, 1),  /* X10 */ LCD_BIT(23, 0),
    /* X11 */ LCD_BIT(22, 0),  /* X12 */ LCD_BIT(22, 1),
    /* X13 */ LCD_BIT(22, 2),  /* X14 */ LCD_BIT(22, 3),
    /* X15 */ LCD_BIT(21, 3),  /* X16 */ LCD_BIT(21, 2),
    /* X17 */ LCD_BIT(21, 1),  /* X18 */ LCD_BIT(21, 0),
    /* X19 */ LCD_BIT(20, 0),  /* X20 */ LCD_BIT(20, 1),
    /* X21 */ LCD_BIT(25, 3),
    /* S1  */ LCD_BIT(25, 2),  /* S2  */ LCD_BIT(26, 1),
    /* S3  */ LCD_BIT(26, 0),  /* S4  */ LCD_BIT(27, 0),
    /* S5  */ LCD_BIT(27, 1),  /* S6  */ LCD_BIT(27, 2),
    /* S7  */ LCD_BIT(27, 3),  /* S8  */ LCD_BIT(19, 0),
    /* S9  */ LCD_BIT(19, 2),  /* S10 */ LCD_BIT(19, 3),
    /* S11 */ LCD_BIT(19, 1),  /* S12 */ LCD_BIT(26, 3),
    /* S13 */ LCD_BIT(26, 2),  /* S14 */ LCD_BIT(20, 2),
    /* S15 */ LCD_BIT(16, 0),  /* S16 */ LCD_BIT(14, 0),
    /* S17 */ LCD_BIT(12, 0),  /* S18 */ LCD_BIT(10, 0),
    /* S19 */ LCD_BIT(8, 3),   /* S20 */ LCD_BIT(8, 2),
    /* S21 */ LCD_BIT(8, 1),   /* S22 */ LCD_BIT(2, 0),
    /* S23 */ LCD_BIT(0, 0),   /* S24 */ LCD_BIT(4, 0),
    /* S25 */ LCD_BIT(6, 3),   /* S26 */ LCD_BIT(18, 0),
    /* S27 */ LCD_BIT(6, 2),   /* S28 */ LCD_BIT(6, 1),
    /* S29 */ LCD_BIT(6, 0),   /* S30 */ LCD_BIT(7, 0),
    /* S31 */ LCD_BIT(7, 1),   /* S32 */ LCD_BIT(8, 0),
    /* S33 */ LCD_BIT(7, 2),   /* S34 */ LCD_BIT(7, 3),
};

/* 条目数必须与 lcm59020_symbol_t 一致，漏填时编译失败（而不是静默补 0） */
typedef char lcm59020_symbol_map_size_check[
    (sizeof(s_symbol_map) / sizeof(s_symbol_map[0]) == (uint32_t)LCM59020_SYM_NUM) ? 1 : -1];

/* D1~D4 的小数/负号点位 */
static const lcm59020_symbol_t s_mark_map[4] =
{
    LCM59020_SYM_MARK_D1,
    LCM59020_SYM_MARK_D2,
    LCM59020_SYM_MARK_D3,
    LCM59020_SYM_MARK_D4,
};

/* 弧形刻度段数（X1~X21 连续编号） */
#define LCM59020_SCALE_TICKS            ((uint16_t)((uint16_t)LCM59020_SYM_X21 - \
                                                     (uint16_t)LCM59020_SYM_X1 + 1U))

/* 全部单位图标；切换单位前先整组关闭 */
static const lcm59020_symbol_t s_unit_symbols[] =
{
    LCM59020_SYM_MA,
    LCM59020_SYM_PERCENT,
    LCM59020_SYM_KPA,
    LCM59020_SYM_CELSIUS,
    LCM59020_SYM_KGF_CM2,
    LCM59020_SYM_MMH2O_1,
    LCM59020_SYM_MMH2O_2,
    LCM59020_SYM_MMH2O_3,
    LCM59020_SYM_PSI,
    LCM59020_SYM_BAR,
    LCM59020_SYM_MMHG,
    LCM59020_SYM_MPA_1,
    LCM59020_SYM_MPA_2,
};

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  七段位掩码表（ASCII 0x20~0x7F；表内未列的字符按空格处理）
* @note   bit0~bit6 = A~G。菜单/日志实际只用到 0~9、A/a、B/b、C/c、D/d、E、F、H/h、
*         L、P、r、t、U/u、'-'，其余位置保持 0。
*/
static const uint8_t s_char_masks[96] =
{
    ['-' - 0x20] = 0x40U,   /* G */
    ['0' - 0x20] = 0x3FU,   /* ABCDEF */
    ['1' - 0x20] = 0x06U,   /* BC */
    ['2' - 0x20] = 0x5BU,   /* ABDEG */
    ['3' - 0x20] = 0x4FU,   /* ABCDG */
    ['4' - 0x20] = 0x66U,   /* BCFG */
    ['5' - 0x20] = 0x6DU,   /* ACDFG */
    ['6' - 0x20] = 0x7DU,   /* ACDEFG */
    ['7' - 0x20] = 0x07U,   /* ABC */
    ['8' - 0x20] = 0x7FU,   /* ABCDEFG */
    ['9' - 0x20] = 0x6FU,   /* ABCDFG */
    ['A' - 0x20] = 0x77U,   /* ABCEFG */
    ['B' - 0x20] = 0x7CU,   /* CDEFG */
    ['C' - 0x20] = 0x39U,   /* ADEF */
    ['D' - 0x20] = 0x5EU,   /* BCDEG */
    ['E' - 0x20] = 0x79U,   /* ADEFG */
    ['F' - 0x20] = 0x71U,   /* AEFG */
    ['G' - 0x20] = 0x3DU,   /* ACDEF，7 段近似 */
    ['H' - 0x20] = 0x76U,   /* BCEFG */
    ['I' - 0x20] = 0x06U,   /* BC，7 段近似 */
    ['K' - 0x20] = 0x76U,   /* BCEFG，7 段近似 */
    ['L' - 0x20] = 0x38U,   /* DEF */
    ['M' - 0x20] = 0x37U,   /* ABCEF，7 段近似 */
    ['N' - 0x20] = 0x54U,   /* CEG，7 段近似（小写 n 形） */
    ['O' - 0x20] = 0x3FU,   /* ABCDEF，同 0 */
    ['P' - 0x20] = 0x73U,   /* ABEFG */
    ['R' - 0x20] = 0x77U,   /* ABCEFG，7 段近似 */
    ['S' - 0x20] = 0x6DU,   /* ACDFG，同 5 */
    ['U' - 0x20] = 0x3EU,   /* BCDEF */
    ['V' - 0x20] = 0x3EU,   /* BCDEF，7 段近似 */
    ['Y' - 0x20] = 0x6EU,   /* BCDEFG，7 段近似 */
    ['Z' - 0x20] = 0x5BU,   /* ABDEG，同 2 */
    ['a' - 0x20] = 0x77U,   /* ABCEFG */
    ['b' - 0x20] = 0x7CU,   /* CDEFG */
    ['c' - 0x20] = 0x58U,   /* DEG */
    ['d' - 0x20] = 0x5EU,   /* BCDEG */
    ['g' - 0x20] = 0x6FU,   /* ABCDFG，7 段近似 */
    ['h' - 0x20] = 0x74U,   /* CEFG */
    ['n' - 0x20] = 0x54U,   /* CEG */
    ['o' - 0x20] = 0x5CU,   /* CDEG */
    ['r' - 0x20] = 0x50U,   /* EG */
    ['t' - 0x20] = 0x78U,   /* DEFG */
    ['u' - 0x20] = 0x3EU,   /* BCDEF */
    ['y' - 0x20] = 0x6EU,   /* BCDEFG，7 段近似 */
    ['/' - 0x20] = 0x46U,   /* BCG，7 段近似 */
    ['=' - 0x20] = 0x40U,   /* G，7 段近似 */
};

/**
* @brief  把字符转换成七段位掩码
* @param  ch 字符
* @retval bit0~bit6 = A~G，0 表示空格
*/
static uint8_t lcm59020_char_mask(char ch)
{
    uint8_t index = (uint8_t)ch;

    if ((index < 0x20U) || (index > 0x7FU))
    {
        return 0U;
    }

    return s_char_masks[index - 0x20U];
}

/**
* @brief  配置背光使能引脚（PB7，推挽输出，默认熄灭，等 LCD 偏压打开后再点亮）
* @retval 无
*/
static void lcm59020_backlight_init(void)
{
    std_gpio_init_t gpio;

    std_gpio_reset_pin(DPS_LCD_BL_PORT, DPS_LCD_BL_PIN);
    std_gpio_struct_init(&gpio);
    gpio.pin = DPS_LCD_BL_PIN;
    gpio.mode = GPIO_MODE_OUTPUT;
    gpio.pull = GPIO_NOPULL;
    gpio.output_type = GPIO_OUTPUT_PUSHPULL;
    std_gpio_init(DPS_LCD_BL_PORT, &gpio);
}

/**
* @brief  初始化 LCD 后端：初始化 HT1620、清空 RAM、打开 LCD、点亮背光
* @retval RT_EOK 成功
*/
static rt_err_t lcm59020_init(void)
{
    rt_err_t err;

    err = ht1620_init();
    if (err != RT_EOK)
    {
        return err;
    }

    /* 读回自检：写互补图样再读回比对，判断芯片串口/RAM 是否正常（结果打印到 RTT）。
     * 此时 LCD 偏压尚未打开，自检图样不可见；下面的 clear+flush 会把 RAM 覆盖成全 0。
     * 自检通过只说明芯片通信正常，晶振/偏压/玻璃仍要另查。 */
    (void)ht1620_selftest();

    /* 先把 RAM 清零再开 LCD，避免上电瞬间显示随机内容 */
    lcm59020_clear();
    lcm59020_flush();

    /* 背光引脚先配置为熄灭，等 LCD 偏压打开后再点亮 */
    lcm59020_backlight_init();

#if (LCM59020_OSC_STABLE_MS == 0U)
    ht1620_display_on();
    if (s_backlight_on)
    {
        std_gpio_set_pin(DPS_LCD_BL_PORT, DPS_LCD_BL_PIN);
    }
#else
    /* 不等晶振：记录节拍后立即返回，LCD ON / 背光交给 lcm59020_service() */
    s_osc_tick = rt_tick_get();
    s_lcd_on_pending = true;
#endif

    return RT_EOK;
}

/**
* @brief  清空影子 RAM
* @retval 无
*/
void lcm59020_clear(void)
{
    memset(s_lcd_ram, 0, sizeof(s_lcd_ram));
}

/**
* @brief  把影子 RAM 整帧写入 HT1620
* @retval 无
*/
void lcm59020_flush(void)
{
    ht1620_write_all(s_lcd_ram);
}

/**
* @brief  设置/清除一个显示点
* @param  seg HT1620 SEG 号 0~31（本板接 0~27，SEG28~SEG31 未接）
* @param  com COM 序号 0~3
* @param  on  true=点亮
* @retval 无
*/
void lcm59020_set_bit(uint8_t seg, uint8_t com, bool on)
{
    if ((seg >= LCM59020_SEG_COUNT) || (com >= LCM59020_COM_COUNT))
    {
        return;
    }

    if (on)
    {
        s_lcd_ram[seg] |= (uint8_t)(1U << com);
    }
    else
    {
        s_lcd_ram[seg] &= (uint8_t)~(1U << com);
    }
}

/**
* @brief  读取影子 RAM 中的一个显示点
* @param  seg HT1620 SEG 号 0~31（本板接 0~27，SEG28~SEG31 未接）
* @param  com COM 序号 0~3
* @retval true=点亮；参数越界返回 false
*/
bool lcm59020_get_bit(uint8_t seg, uint8_t com)
{
    if ((seg >= LCM59020_SEG_COUNT) || (com >= LCM59020_COM_COUNT))
    {
        return false;
    }

    return (s_lcd_ram[seg] & (uint8_t)(1U << com)) != 0U;
}

/**
* @brief  设置/清除一个原始符号
* @param  sym 符号编号
* @param  on  true=点亮
* @retval 无
*/
void lcm59020_set_symbol(lcm59020_symbol_t sym, bool on)
{
    if ((uint32_t)sym >= (uint32_t)LCM59020_SYM_NUM)
    {
        return;
    }

    lcm59020_set_bit(s_symbol_map[sym].seg, s_symbol_map[sym].com, on);
}

/**
* @brief  批量设置/清除一组符号
* @param  syms  符号数组
* @param  count 数量
* @param  on    true=点亮
* @retval 无
*/
static void lcm59020_set_symbols(const lcm59020_symbol_t *syms, uint8_t count, bool on)
{
    uint8_t i;

    for (i = 0U; i < count; i++)
    {
        lcm59020_set_symbol(syms[i], on);
    }
}

/**
* @brief  设置/清除 D1~D4 的负号/小数点位
* @param  pos D1~D4 的位置（0~3）
* @param  on  true=点亮
* @retval 无
*/
void lcm59020_set_mark(uint8_t pos, bool on)
{
    if (pos < (uint8_t)(sizeof(s_mark_map) / sizeof(s_mark_map[0])))
    {
        lcm59020_set_symbol(s_mark_map[pos], on);
    }
}

/**
* @brief  在指定数码管上显示一个字符
* @param  pos 数码管位置（0~7，对应 D1~D8）
* @param  ch  字符
* @retval 无
* @note   只改影子 RAM，需 lcm59020_flush() 生效。
*/
void lcm59020_show_char(uint8_t pos, char ch)
{
    uint8_t mask;
    uint8_t i;

    if (pos >= LCM59020_DIGIT_COUNT)
    {
        return;
    }

    mask = lcm59020_char_mask(ch);

    for (i = 0U; i < 7U; i++)
    {
        lcm59020_set_bit(s_digit_map[pos][i].seg,
                         s_digit_map[pos][i].com,
                         (mask & (uint8_t)(1U << i)) != 0U);
    }
}

/**
* @brief  设置单位（先关闭全部单位图标，再点亮目标单位）
* @param  unit 单位
* @retval 无
* @note   面板只为 MPa/kPa/bar/psi/kgf/cm2/mmH2O/mmHg/℃/%/mA 提供图标；
*         文档新增的 Pa/mbar/mH2O/m/mm 没有图标，只关闭其它单位，短代码由 prompt 显示。
*/
static void lcm59020_set_unit(display_unit_t unit)
{
    lcm59020_set_symbols(s_unit_symbols,
                         (uint8_t)(sizeof(s_unit_symbols) / sizeof(s_unit_symbols[0])),
                         false);

    switch (unit)
    {
    case DISPLAY_UNIT_MPA:
        lcm59020_set_symbol(LCM59020_SYM_MPA_1, true);
        lcm59020_set_symbol(LCM59020_SYM_MPA_2, true);
        break;
    case DISPLAY_UNIT_C:
        lcm59020_set_symbol(LCM59020_SYM_CELSIUS, true);
        break;
    case DISPLAY_UNIT_KPA:
        lcm59020_set_symbol(LCM59020_SYM_KPA, true);
        break;
    case DISPLAY_UNIT_MA:
        lcm59020_set_symbol(LCM59020_SYM_MA, true);
        break;
    case DISPLAY_UNIT_PERCENT:
        lcm59020_set_symbol(LCM59020_SYM_PERCENT, true);
        break;
    case DISPLAY_UNIT_KGF_CM2:
        lcm59020_set_symbol(LCM59020_SYM_KGF_CM2, true);
        break;
    case DISPLAY_UNIT_MMH2O:
        lcm59020_set_symbol(LCM59020_SYM_MMH2O_1, true);
        lcm59020_set_symbol(LCM59020_SYM_MMH2O_2, true);
        lcm59020_set_symbol(LCM59020_SYM_MMH2O_3, true);
        break;
    case DISPLAY_UNIT_PSI:
        lcm59020_set_symbol(LCM59020_SYM_PSI, true);
        break;
    case DISPLAY_UNIT_BAR:
        lcm59020_set_symbol(LCM59020_SYM_BAR, true);
        break;
    case DISPLAY_UNIT_MMHG:
        lcm59020_set_symbol(LCM59020_SYM_MMHG, true);
        break;
    case DISPLAY_UNIT_PA:       /* 以下单位面板无图标，单位短码由 prompt 显示 */
    case DISPLAY_UNIT_MBAR:
    case DISPLAY_UNIT_MH2O:
    case DISPLAY_UNIT_M:
    case DISPLAY_UNIT_MM:
    case DISPLAY_UNIT_NONE:
    default:
        break;
    }
}

/**
* @brief  开关一个语义图标
* @param  icon 图标编号
* @param  on   true=点亮
* @retval 无
*/
static void lcm59020_set_icon(display_icon_t icon, bool on)
{
    switch (icon)
    {
    case DISPLAY_ICON_ALARM:        lcm59020_set_symbol(LCM59020_SYM_WARNING, on); break;
    case DISPLAY_ICON_CLOCK:        lcm59020_set_symbol(LCM59020_SYM_CLOCK, on); break;
    case DISPLAY_ICON_BATTERY:      lcm59020_set_symbol(LCM59020_SYM_BATTERY, on); break;
    case DISPLAY_ICON_BATTERY_1:    lcm59020_set_symbol(LCM59020_SYM_BATTERY_1, on); break;
    case DISPLAY_ICON_BATTERY_2:    lcm59020_set_symbol(LCM59020_SYM_BATTERY_2, on); break;
    case DISPLAY_ICON_BATTERY_3:    lcm59020_set_symbol(LCM59020_SYM_BATTERY_3, on); break;
    case DISPLAY_ICON_TRIANGLE_UP:  lcm59020_set_symbol(LCM59020_SYM_TRIANGLE_UP, on); break;
    case DISPLAY_ICON_TRIANGLE_MID: lcm59020_set_symbol(LCM59020_SYM_TRIANGLE_MID, on); break;
    case DISPLAY_ICON_TRIANGLE_DOWN: lcm59020_set_symbol(LCM59020_SYM_TRIANGLE_DOWN, on); break;
    default: break;
    }
}

/**
* @brief  设置弧形刻度（单指针：点亮 X1~X21 中的一个）
* @param  permille 千分比 0~1000
* @retval 无
* @note   0 对应 X1，1000 对应 X21；若实物是条形刻度而不是指针，改成按比例点亮前缀。
*/
static void lcm59020_set_scale(uint16_t permille)
{
    uint8_t i;
    uint8_t tick;

    for (i = 0U; i < (uint8_t)LCM59020_SCALE_TICKS; i++)
    {
        lcm59020_set_symbol((lcm59020_symbol_t)((uint8_t)LCM59020_SYM_X1 + i), false);
    }

    if (permille > 1000U)
    {
        permille = 1000U;
    }

    tick = (uint8_t)(((uint32_t)permille * (uint32_t)(LCM59020_SCALE_TICKS - 1U) + 500U) / 1000U);
    lcm59020_set_symbol((lcm59020_symbol_t)((uint8_t)LCM59020_SYM_X1 + tick), true);
}

/**
* @brief  背光控制（PB7 高电平点亮，经 Q1 2N7002 驱动）
* @param  on true=点亮
* @retval 无
*/
static void lcm59020_set_backlight(bool on)
{
    s_backlight_on = on;

    if (on)
    {
        std_gpio_set_pin(DPS_LCD_BL_PORT, DPS_LCD_BL_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_LCD_BL_PORT, DPS_LCD_BL_PIN);
    }
}

/**
* @brief  设置/清除某一位后面的小数/负号点（display_ops 适配）
* @param  pos 逻辑字符位
* @param  on  true=点亮
* @retval 无
*/
static void lcm59020_set_decimal_point(uint8_t pos, bool on)
{
    lcm59020_set_mark(pos, on);
}

/**
* @brief  段码全量测试图：D1~D8 显示 12345678 并点亮全部 X/S 符号
* @retval 无
*/
void lcm59020_test_pattern(void)
{
    uint8_t i;

    lcm59020_clear();

    for (i = 0U; i < LCM59020_DIGIT_COUNT; i++)
    {
        lcm59020_show_char(i, (char)('1' + i));
    }

    for (i = 0U; i < (uint8_t)LCM59020_SYM_NUM; i++)
    {
        lcm59020_set_symbol((lcm59020_symbol_t)i, true);
    }

    lcm59020_flush();
}

/* 段码短显示要区分 P97（拟合标定）与 P96（温度补偿）：选点数页 "Ft5"/"tC5"、逐点页 "F "/"t " */
#define LCM59020_PAGE_FIT               (97U)

/**
* @brief  把“前缀 + 文本”排进通用字段的前 digits 位
* @param  digits 可用数位（LCM59020_TEXT_DIGITS）
* @param  prefix 前缀（可为 RT_NULL），只用 7 段能显示的字符，如 "F " / "tC"
* @param  text   主值文本（已格式化，可含 '.' / '-'）
* @retval 无
* @note   '.' 不占位，点亮前一位的点位（只有 D1~D4 有独立点位，第 5 位后的小数点丢弃）。
*         前缀 + 文本放不下时先丢前缀，再从尾部截断文本，优先保证主值完整。
*         只写影子 RAM，不刷屏。
*/
static void lcm59020_show_brief(uint8_t digits, const char *prefix, const char *text)
{
    const char *p;
    uint8_t text_len = 0U;
    uint8_t prefix_len = 0U;
    uint8_t pos = 0U;

    if (text == RT_NULL)
    {
        return;
    }

    for (p = text; *p != '\0'; p++)
    {
        if (*p != '.')
        {
            text_len++;
        }
    }

    if (prefix != RT_NULL)
    {
        for (p = prefix; *p != '\0'; p++)
        {
            prefix_len++;
        }

        if ((uint16_t)prefix_len + (uint16_t)text_len > (uint16_t)digits)
        {
            prefix = RT_NULL;
        }
    }

    for (p = prefix; (p != RT_NULL) && (*p != '\0') && (pos < digits); p++)
    {
        lcm59020_show_char(pos, *p);
        pos++;
    }

    for (p = text; (*p != '\0') && (pos < digits); p++)
    {
        if (*p == '.')
        {
            if (pos > 0U)
            {
                lcm59020_set_mark((uint8_t)(pos - 1U), true);
            }
            continue;
        }

        lcm59020_show_char(pos, *p);
        pos++;
    }
}

/**
* @brief  把 3 字符提示写到 D6~D8（文档的“提示符区”）
* @param  prompt 提示文本，可为 RT_NULL
* @retval 无
* @note   只写影子 RAM，不刷屏；超过 3 字符截断。
*/
static void lcm59020_show_prompt(const char *prompt)
{
    uint8_t i;

    if (prompt == RT_NULL)
    {
        return;
    }

    for (i = 0U; (i < 3U) && (prompt[i] != '\0'); i++)
    {
        lcm59020_show_char((uint8_t)(LCM59020_TEXT_DIGITS + i), prompt[i]);
    }
}

/**
* @brief  显示一屏完整界面（段码短显示）
* @param  screen 界面内容（屏幕无关的页面模型）
* @retval 无
* @note   D1~D5 显示主值，D6~D8 显示 3 字符提示（文档菜单提示/PV/单位短码）；
*         PIN/编辑页按 cursor_pos 在闪烁隐藏相位灭掉当前位；cursor_pos 为 NONE 时
*         blink_hide 会隐藏整段主值（dAL 超量程闪烁）。
*/
static void lcm59020_show_screen(const display_screen_t *screen)
{
    const char *prompt = RT_NULL;
    const char *text = RT_NULL;
    uint16_t scale;

    if (screen == RT_NULL)
    {
        return;
    }

    prompt = screen->prompt;

    switch (screen->kind)
    {
    case DISPLAY_SCREEN_SELECT:
        text = screen->label;
        break;

    case DISPLAY_SCREEN_ENUM:
        text = (screen->option_active != 0U) ? "1" : "0";
        break;

    case DISPLAY_SCREEN_COUNT:
        if (prompt == RT_NULL)
        {
            prompt = (screen->number == LCM59020_PAGE_FIT) ? "Ft" : "tC";
        }
        text = screen->value;
        break;

    case DISPLAY_SCREEN_POINT:
        if (prompt == RT_NULL)
        {
            prompt = (screen->number == LCM59020_PAGE_FIT) ? "F " : "t ";
        }
        text = screen->value;
        break;

    case DISPLAY_SCREEN_TEMP:
        if (prompt == RT_NULL)
        {
            prompt = "t";
        }
        text = screen->value;
        break;

    case DISPLAY_SCREEN_PIN:
    case DISPLAY_SCREEN_ITEM:
    case DISPLAY_SCREEN_EDIT:
    case DISPLAY_SCREEN_CHOICE:
    case DISPLAY_SCREEN_NORMAL:
    default:
        text = screen->value;
        break;
    }

    scale = screen->progress;
    if (screen->toast)
    {
        if (screen->toast_ok)
        {
            scale = 1000U;                      /* 保存成功：满刻度 */
        }
        else
        {
            text = screen->toast_title;         /* 失败："E-n" */
        }
    }

    lcm59020_clear();
    lcm59020_show_prompt(prompt);

    if (screen->blink_hide && (screen->cursor_pos == DISPLAY_CURSOR_NONE))
    {
        /* 整段主值闪烁的隐藏相位（dAL） */
    }
    else
    {
        lcm59020_show_brief(LCM59020_TEXT_DIGITS, RT_NULL, text);

        if (screen->blink_hide && (screen->cursor_pos < LCM59020_TEXT_DIGITS))
        {
            lcm59020_show_char(screen->cursor_pos, ' ');
        }
    }

    lcm59020_set_unit(screen->unit);

    if (scale != DISPLAY_PROGRESS_NONE)
    {
        lcm59020_set_scale(scale);
    }

    lcm59020_flush();
}

/**
* @brief  掉电紧急消隐（PVD 欠压中断里调用）
* @retval 无
* @note   先发 HT1620 LCD OFF 关闭偏压发生器，再关背光；之后无论 VDD 继续跌落
*         还是 MCU 欠压乱跑，LCD 玻璃都不再被驱动，避免掉电花屏。
*/
static void lcm59020_power_off(void)
{
    s_power_low = true;
    ht1620_display_off();
    std_gpio_reset_pin(DPS_LCD_BL_PORT, DPS_LCD_BL_PIN);
}

/**
* @brief  供电恢复后恢复显示（PVD 恢复中断里调用）
* @retval 无
* @note   先重写整帧显存（LCD OFF 期间写入），再打开 LCD 偏压，最后按原状态恢复背光；
*         若上电晶振等待尚未结束（s_lcd_on_pending），留给 lcm59020_service() 按时开屏。
*/
static void lcm59020_power_on(void)
{
    s_power_low = false;
    lcm59020_flush();

    if (!s_lcd_on_pending)
    {
        ht1620_display_on();

        if (s_backlight_on)
        {
            std_gpio_set_pin(DPS_LCD_BL_PORT, DPS_LCD_BL_PIN);
        }
    }
}

/**
* @brief  周期服务（菜单线程 10 ms 调用）：非阻塞完成上电延时开屏
* @retval 无
* @note   等 LCM59020_OSC_STABLE_MS 后再发 LCD ON 并点亮背光；欠压期间不开屏。
*/
static void lcm59020_service(void)
{
    if (!s_lcd_on_pending || s_power_low)
    {
        return;
    }

    if ((rt_tick_t)(rt_tick_get() - s_osc_tick) <
        rt_tick_from_millisecond((rt_int32_t)LCM59020_OSC_STABLE_MS))
    {
        return;
    }

    s_lcd_on_pending = false;
    ht1620_display_on();

    if (s_backlight_on)
    {
        std_gpio_set_pin(DPS_LCD_BL_PORT, DPS_LCD_BL_PIN);
    }
}

/*-------------------------------------------variables------------------------------------------*/
/**
* 屏幕 A 显示后端：LCM59020 段码屏（HT1620 控制器）。
* 上层只通过 display.h 使用；换屏时新增另一个 ops 表并在 rtconfig.h 选择。
* digit_count 是“通用文本字段”的位数（D1~D5），不是硬件数码管总数（8）。
*/
const display_ops_t display_lcm59020_ops =
{
    .name = "LCM59020",
    .digit_count = LCM59020_TEXT_DIGITS,
    .init = lcm59020_init,
    .clear = lcm59020_clear,
    .flush = lcm59020_flush,
    .show_char = lcm59020_show_char,
    .set_decimal_point = lcm59020_set_decimal_point,
    .set_unit = lcm59020_set_unit,
    .set_icon = lcm59020_set_icon,
    .set_scale = lcm59020_set_scale,
    .set_backlight = lcm59020_set_backlight,
    .show_screen = lcm59020_show_screen,
    .power_off = lcm59020_power_off,
    .power_on = lcm59020_power_on,
    .service = lcm59020_service,
};

#endif /* DPS_DISPLAY_LCM59020 */
