/************************************************************************************************/
/**
* @file               display_lcm59020.c
* @author             2088 Project
* @brief              第一版显示后端：LCM59020 段码 LCD（HT1620）实现。
*
*                     本层只处理“面板语义”：段码表、数码管字符、单位/图标/刻度到 S/X 段的
*                     映射；CS/WR/DATA 时序和显示 RAM 写入由 ht1620.c 负责。
*
*                     段码表来自 ../DOC/LCM59020_段码排布说明.md 第 6 节：
*                     地址 = SEG 线号，bit0~bit3 = 模组 COM1~COM4。
*                     大号 D1~D5 与 小号 D6~D8 的 A~D 在 COM 上的顺序不同，表内已逐点写明。
*
* @attention
* 资料冲突：模组说明写 CS 高有效、RC 256K 时钟；HT1620 手册为 CS 低有效、32.768kHz 晶振。
* 底层按 HT1620 手册实现；若实物 CS 经反相器，改 ht1620.c 的 HT1620_CS_ACTIVE_HIGH。
* COM1~COM4 按顺序对应 HT1620 COM0~COM3，上板整行错位时先核对接线再调段表。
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
#include "display_lcm59020.h"
#include "ht1620.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 七段位序：bit0=A ... bit6=G */
#define LCD_CH_A                        (1U << 0)
#define LCD_CH_B                        (1U << 1)
#define LCD_CH_C                        (1U << 2)
#define LCD_CH_D                        (1U << 3)
#define LCD_CH_E                        (1U << 4)
#define LCD_CH_F                        (1U << 5)
#define LCD_CH_G                        (1U << 6)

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
/* 影子 RAM：索引=SEG 地址，bit0~bit3=COM1~COM4 */
static uint8_t s_lcd_ram[LCM59020_SEG_COUNT];

/**
* 数码管段表：行=D1~D8，列=A~G。
* D1~D5：A/B/C/D = COM1~COM4；E=COM3、F=COM1、G=COM2。
* D6~D8：A/B/C/D = COM4~COM1（反序）；E=COM1、F=COM3、G=COM2。
*/
static const lcm59020_bit_t s_digit_map[][7] =
{
    /* D1 */ { LCD_BIT(14, 0), LCD_BIT(14, 1), LCD_BIT(14, 2), LCD_BIT(14, 3),
               LCD_BIT(13, 2), LCD_BIT(13, 0), LCD_BIT(13, 1) },
    /* D2 */ { LCD_BIT(16, 0), LCD_BIT(16, 1), LCD_BIT(16, 2), LCD_BIT(16, 3),
               LCD_BIT(15, 2), LCD_BIT(15, 0), LCD_BIT(15, 1) },
    /* D3 */ { LCD_BIT(18, 0), LCD_BIT(18, 1), LCD_BIT(18, 2), LCD_BIT(18, 3),
               LCD_BIT(17, 2), LCD_BIT(17, 0), LCD_BIT(17, 1) },
    /* D4 */ { LCD_BIT(20, 0), LCD_BIT(20, 1), LCD_BIT(20, 2), LCD_BIT(20, 3),
               LCD_BIT(19, 2), LCD_BIT(19, 0), LCD_BIT(19, 1) },
    /* D5 */ { LCD_BIT(22, 0), LCD_BIT(22, 1), LCD_BIT(22, 2), LCD_BIT(22, 3),
               LCD_BIT(21, 2), LCD_BIT(21, 0), LCD_BIT(21, 1) },
    /* D6 */ { LCD_BIT(30, 3), LCD_BIT(30, 2), LCD_BIT(30, 1), LCD_BIT(30, 0),
               LCD_BIT(31, 0), LCD_BIT(31, 2), LCD_BIT(31, 1) },
    /* D7 */ { LCD_BIT(28, 3), LCD_BIT(28, 2), LCD_BIT(28, 1), LCD_BIT(28, 0),
               LCD_BIT(29, 0), LCD_BIT(29, 2), LCD_BIT(29, 1) },
    /* D8 */ { LCD_BIT(26, 3), LCD_BIT(26, 2), LCD_BIT(26, 1), LCD_BIT(26, 0),
               LCD_BIT(27, 0), LCD_BIT(27, 2), LCD_BIT(27, 1) },
};

/* 行数必须与 LCM59020_DIGIT_COUNT 一致，漏填时编译失败（而不是静默补 0） */
typedef char lcm59020_digit_map_size_check[
    (sizeof(s_digit_map) / sizeof(s_digit_map[0]) == (uint32_t)LCM59020_DIGIT_COUNT) ? 1 : -1];

/**
* 特殊符号表：顺序必须与 lcm59020_symbol_t 一致（X1~X21，S1~S34）。
* 每一行对应排布说明第 6 节表格中的一个 (SEG, COM) 单元。
*/
static const lcm59020_bit_t s_symbol_map[] =
{
    /* X1  */ LCD_BIT(6, 2),   /* X2  */ LCD_BIT(6, 3),
    /* X3  */ LCD_BIT(7, 3),   /* X4  */ LCD_BIT(7, 2),
    /* X5  */ LCD_BIT(7, 1),   /* X6  */ LCD_BIT(7, 0),
    /* X7  */ LCD_BIT(8, 0),   /* X8  */ LCD_BIT(8, 1),
    /* X9  */ LCD_BIT(8, 2),   /* X10 */ LCD_BIT(8, 3),
    /* X11 */ LCD_BIT(9, 3),   /* X12 */ LCD_BIT(9, 2),
    /* X13 */ LCD_BIT(9, 1),   /* X14 */ LCD_BIT(9, 0),
    /* X15 */ LCD_BIT(10, 0),  /* X16 */ LCD_BIT(10, 1),
    /* X17 */ LCD_BIT(10, 2),  /* X18 */ LCD_BIT(10, 3),
    /* X19 */ LCD_BIT(11, 3),  /* X20 */ LCD_BIT(11, 2),
    /* X21 */ LCD_BIT(6, 0),
    /* S1  */ LCD_BIT(6, 1),   /* S2  */ LCD_BIT(5, 2),
    /* S3  */ LCD_BIT(5, 3),   /* S4  */ LCD_BIT(4, 3),
    /* S5  */ LCD_BIT(4, 2),   /* S6  */ LCD_BIT(4, 1),
    /* S7  */ LCD_BIT(4, 0),   /* S8  */ LCD_BIT(12, 3),
    /* S9  */ LCD_BIT(12, 1),  /* S10 */ LCD_BIT(12, 0),
    /* S11 */ LCD_BIT(12, 2),  /* S12 */ LCD_BIT(5, 0),
    /* S13 */ LCD_BIT(5, 1),   /* S14 */ LCD_BIT(11, 1),
    /* S15 */ LCD_BIT(15, 3),  /* S16 */ LCD_BIT(17, 3),
    /* S17 */ LCD_BIT(19, 3),  /* S18 */ LCD_BIT(21, 3),
    /* S19 */ LCD_BIT(23, 0),  /* S20 */ LCD_BIT(23, 1),
    /* S21 */ LCD_BIT(23, 2),  /* S22 */ LCD_BIT(29, 3),
    /* S23 */ LCD_BIT(31, 3),  /* S24 */ LCD_BIT(27, 3),
    /* S25 */ LCD_BIT(25, 0),  /* S26 */ LCD_BIT(13, 3),
    /* S27 */ LCD_BIT(25, 1),  /* S28 */ LCD_BIT(25, 2),
    /* S29 */ LCD_BIT(25, 3),  /* S30 */ LCD_BIT(24, 3),
    /* S31 */ LCD_BIT(24, 2),  /* S32 */ LCD_BIT(23, 3),
    /* S33 */ LCD_BIT(24, 1),  /* S34 */ LCD_BIT(24, 0),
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
* @brief  把字符转换成七段位掩码
* @param  ch 字符
* @retval bit0~bit6 = A~G，0 表示空格
*/
static uint8_t lcm59020_char_mask(char ch)
{
    switch (ch)
    {
    case '0': return (uint8_t)(LCD_CH_A | LCD_CH_B | LCD_CH_C | LCD_CH_D | LCD_CH_E | LCD_CH_F);
    case '1': return (uint8_t)(LCD_CH_B | LCD_CH_C);
    case '2': return (uint8_t)(LCD_CH_A | LCD_CH_B | LCD_CH_D | LCD_CH_E | LCD_CH_G);
    case '3': return (uint8_t)(LCD_CH_A | LCD_CH_B | LCD_CH_C | LCD_CH_D | LCD_CH_G);
    case '4': return (uint8_t)(LCD_CH_B | LCD_CH_C | LCD_CH_F | LCD_CH_G);
    case '5': return (uint8_t)(LCD_CH_A | LCD_CH_C | LCD_CH_D | LCD_CH_F | LCD_CH_G);
    case '6': return (uint8_t)(LCD_CH_A | LCD_CH_C | LCD_CH_D | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case '7': return (uint8_t)(LCD_CH_A | LCD_CH_B | LCD_CH_C);
    case '8': return (uint8_t)(LCD_CH_A | LCD_CH_B | LCD_CH_C | LCD_CH_D | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case '9': return (uint8_t)(LCD_CH_A | LCD_CH_B | LCD_CH_C | LCD_CH_D | LCD_CH_F | LCD_CH_G);

    case 'A':
    case 'a': return (uint8_t)(LCD_CH_A | LCD_CH_B | LCD_CH_C | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case 'B':
    case 'b': return (uint8_t)(LCD_CH_C | LCD_CH_D | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case 'C': return (uint8_t)(LCD_CH_A | LCD_CH_D | LCD_CH_E | LCD_CH_F);
    case 'c': return (uint8_t)(LCD_CH_D | LCD_CH_E | LCD_CH_G);
    case 'D':
    case 'd': return (uint8_t)(LCD_CH_B | LCD_CH_C | LCD_CH_D | LCD_CH_E | LCD_CH_G);
    case 'E': return (uint8_t)(LCD_CH_A | LCD_CH_D | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case 'F': return (uint8_t)(LCD_CH_A | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case 'H': return (uint8_t)(LCD_CH_B | LCD_CH_C | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case 'h': return (uint8_t)(LCD_CH_C | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case 'L': return (uint8_t)(LCD_CH_D | LCD_CH_E | LCD_CH_F);
    case 'P': return (uint8_t)(LCD_CH_A | LCD_CH_B | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case 'r': return (uint8_t)(LCD_CH_E | LCD_CH_G);
    case 't': return (uint8_t)(LCD_CH_D | LCD_CH_E | LCD_CH_F | LCD_CH_G);
    case 'U':
    case 'u': return (uint8_t)(LCD_CH_B | LCD_CH_C | LCD_CH_D | LCD_CH_E | LCD_CH_F);
    case '-': return (uint8_t)LCD_CH_G;

    default:  return 0U;
    }
}

/**
* @brief  初始化 LCD 后端：初始化 HT1620、清空 RAM、打开 LCD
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

    /* 先把 RAM 清零再开 LCD，避免上电瞬间显示随机内容 */
    lcm59020_clear();
    lcm59020_flush();
    ht1620_display_on();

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
* @param  seg SEG 线号 0~31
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
* @param  seg SEG 线号 0~31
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
* @param  pos 数码管位置（0~7）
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
* @note   LCM59020 没有 "t"（吨）图标，DISPLAY_UNIT_T 只会关闭其它单位。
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
    case DISPLAY_UNIT_T:        /* 该面板无 t 图标 */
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
* @brief  背光控制（当前 LCM59020 模组的背光未接 MCU，空实现）
* @param  on true=点亮
* @retval 无
*/
static void lcm59020_set_backlight(bool on)
{
    (void)on;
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
* @brief  段码全量测试图：显示 12345678 并点亮全部 X/S 符号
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

/*-------------------------------------------variables------------------------------------------*/
/**
* 第一版显示后端：LCM59020 段码屏。
* 上层只通过 display.h 使用；换屏时新增另一个 ops 表即可。
*/
const display_ops_t display_lcm59020_ops =
{
    .name = "LCM59020",
    .digit_count = LCM59020_DIGIT_COUNT,
    .init = lcm59020_init,
    .clear = lcm59020_clear,
    .flush = lcm59020_flush,
    .show_char = lcm59020_show_char,
    .set_decimal_point = lcm59020_set_decimal_point,
    .set_unit = lcm59020_set_unit,
    .set_icon = lcm59020_set_icon,
    .set_scale = lcm59020_set_scale,
    .set_backlight = lcm59020_set_backlight,
};

#endif /* DPS_DISPLAY_LCM59020 */
