/************************************************************************************************/
/**
* @file               bsp_seg.c
* @author             Digital Pressure Switch Project
* @brief              四位数码管动态扫描实现。
*
**************************************************************************************************
* @attention
* 扫描时序（硬件连接说明第 7 节建议）：关闭全部位选 -> 更新段线 -> 打开当前位。
* 位选/段线均低有效：低位选开该位，低段线点亮该段。
*
* 物理位序：seg_digits[] 按 M1->M4 排列，对应 PA11/PA10/PA9/PB1。
* 图纸无法确定 M1~M4 从左到右的实际顺序，若有整体镜像，只需调整该数组顺序。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rthw.h>
#include "bsp_seg.h"

/*-------------------------------------------defines--------------------------------------------*/
#define SEG_THREAD_STACK_SIZE           (320)
#define SEG_THREAD_PRIORITY             (6)         /* 高于 main(10)，扫描节拍稳定 */
#define SEG_THREAD_TIMESLICE            (10)
#define SEG_DIGIT_DWELL_MS              (2)         /* 每位停留 2ms，整帧 8ms */

#define SEG_PATTERN_BLANK               (0x00U)
#define SEG_PATTERN_DASH                (0x40U)     /* 仅 g 段 */
#define SEG_PATTERN_DP                  (0x80U)     /* h 段，推测为小数点 */

/*-----------------------------------------type define------------------------------------------*/
typedef struct
{
    GPIO_t  *port;
    uint32_t pin;
} seg_pin_t;

/*-------------------------------------------variables------------------------------------------*/
/* 段线 a~h（bit0~bit7），有效电平为低 */
static const seg_pin_t seg_pins[8] =
{
    { DPS_SEG_A_PORT, DPS_SEG_A_PIN },
    { DPS_SEG_B_PORT, DPS_SEG_B_PIN },
    { DPS_SEG_C_PORT, DPS_SEG_C_PIN },
    { DPS_SEG_D_PORT, DPS_SEG_D_PIN },
    { DPS_SEG_E_PORT, DPS_SEG_E_PIN },
    { DPS_SEG_F_PORT, DPS_SEG_F_PIN },
    { DPS_SEG_G_PORT, DPS_SEG_G_PIN },
    { DPS_SEG_H_PORT, DPS_SEG_H_PIN },
};

/* 位选 M1~M4，低有效（PNP 高侧驱动） */
static const seg_pin_t seg_digits[4] =
{
    { DPS_DIG_M1_PORT, DPS_DIG_M1_PIN },
    { DPS_DIG_M2_PORT, DPS_DIG_M2_PIN },
    { DPS_DIG_M3_PORT, DPS_DIG_M3_PIN },
    { DPS_DIG_M4_PORT, DPS_DIG_M4_PIN },
};

/* 段码表（bit 置 1 表示该段点亮），0~9 */
static const uint8_t seg_font[10] =
{
    0x3FU,      /* 0: a b c d e f   */
    0x06U,      /* 1: b c           */
    0x5BU,      /* 2: a b d e g     */
    0x4FU,      /* 3: a b c d g     */
    0x66U,      /* 4: b c f g       */
    0x6DU,      /* 5: a c d f g     */
    0x7DU,      /* 6: a c d e f g   */
    0x07U,      /* 7: a b c         */
    0x7FU,      /* 8: a b c d e f g */
    0x6FU,      /* 9: a b c d f g   */
};

/* 菜单/报警需要的字母段码 */
#define SEG_PATTERN_P                   (0x73U)     /* a b e f g：参数编号 P */
#define SEG_PATTERN_E                   (0x79U)     /* a d e f g：报警/错误 E */
#define SEG_PATTERN_A                   (0x77U)     /* a b c e f g：标定点 A */
#define SEG_PATTERN_B                   (0x7CU)     /* c d e f g：标定点 B */
#define SEG_PATTERN_C                   (0x39U)     /* a d e f：标定点 C */

/* 显示缓存：每位的段码 + 小数点掩码，由写者关中断整体更新 */
static volatile uint8_t seg_buffer[4];
static volatile uint8_t seg_dp_mask;
static struct rt_thread seg_thread;
static rt_uint8_t seg_stack[SEG_THREAD_STACK_SIZE];

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  把段码写到段线（低电平点亮）
* @param  pattern 段码，bit0~bit7 对应 a~h
* @param  dp_on   true=点亮 h 段（推测为小数点）
* @retval 无
*/
static void seg_write_pattern(uint8_t pattern, bool dp_on)
{
    uint8_t i;
    uint8_t bits = pattern;

    if (dp_on)
    {
        bits |= SEG_PATTERN_DP;
    }

    for (i = 0U; i < 8U; i++)
    {
        if ((bits & (uint8_t)(1U << i)) != 0U)
        {
            std_gpio_reset_pin(seg_pins[i].port, seg_pins[i].pin);      /* 低：点亮 */
        }
        else
        {
            std_gpio_set_pin(seg_pins[i].port, seg_pins[i].pin);        /* 高：熄灭 */
        }
    }
}

/**
* @brief  关闭全部位选
* @retval 无
*/
static void seg_digits_off(void)
{
    uint8_t i;

    for (i = 0U; i < 4U; i++)
    {
        std_gpio_set_pin(seg_digits[i].port, seg_digits[i].pin);
    }
}

/**
* @brief  整体更新显示缓存（关中断，避免扫描线程读到半新半旧的内容）
* @param  patterns 四位段码
* @param  dp_mask  小数点掩码，bit0~bit3 对应第 0~3 位
* @retval 无
*/
static void seg_commit(const uint8_t patterns[4], uint8_t dp_mask)
{
    rt_base_t level;
    uint8_t i;

    level = rt_hw_interrupt_disable();
    for (i = 0U; i < 4U; i++)
    {
        seg_buffer[i] = patterns[i];
    }
    seg_dp_mask = (uint8_t)(dp_mask & 0x0FU);
    rt_hw_interrupt_enable(level);
}

/**
* @brief  把 ASCII 字符转换成段码
* @param  ch 字符：0~9、P/p、E/e、A/a、B/b、C/c、-、空格；其他字符按消隐处理
* @retval uint8_t 段码，bit 置 1 表示该段点亮
*/
static uint8_t seg_char_pattern(char ch)
{
    if ((ch >= '0') && (ch <= '9'))
    {
        return seg_font[(uint8_t)(ch - '0')];
    }

    switch (ch)
    {
        case 'P':
        case 'p':
            return SEG_PATTERN_P;

        case 'E':
        case 'e':
            return SEG_PATTERN_E;

        case 'A':
        case 'a':
            return SEG_PATTERN_A;

        case 'B':
        case 'b':
            return SEG_PATTERN_B;

        case 'C':
        case 'c':
            return SEG_PATTERN_C;

        case '-':
            return SEG_PATTERN_DASH;

        default:
            return SEG_PATTERN_BLANK;
    }
}

/**
* @brief  扫描线程：逐位刷新，整帧 8ms
* @param  parameter 未使用
* @retval 无
* @note   所有等待都用 rt_thread_mdelay，不会饿死 idle 线程（喂狗依赖 idle）。
*/
static void seg_thread_entry(void *parameter)
{
    uint8_t pos = 0U;

    (void)parameter;

    for (;;)
    {
        /* 1. 关闭全部位选，消除换位期间的鬼影 */
        seg_digits_off();

        /* 2. 输出当前位的段码 */
        seg_write_pattern(seg_buffer[pos], (seg_dp_mask & (uint8_t)(1U << pos)) != 0U);

        /* 3. 打开当前位 */
        std_gpio_reset_pin(seg_digits[pos].port, seg_digits[pos].pin);

        pos = (uint8_t)((pos + 1U) & 0x03U);
        rt_thread_mdelay(SEG_DIGIT_DWELL_MS);
    }
}

/**
* @brief  数码管初始化：配置段线/位选为输出，全灭，并启动扫描线程
* @retval RT_EOK 成功；其他值为线程创建失败
* @note   上电先关全部位选、熄灭全部段线，再把引脚切成输出，避免乱码闪亮。
*/
rt_err_t bsp_seg_init(void)
{
    std_gpio_init_t init;
    rt_err_t result;
    uint8_t i;

    std_rcc_gpio_clk_enable(DPS_GPIOA_CLK);
    std_rcc_gpio_clk_enable(DPS_GPIOB_CLK);

    /* 先把输出寄存器置为"灭"：段线高、位选高 */
    for (i = 0U; i < 8U; i++)
    {
        std_gpio_set_pin(seg_pins[i].port, seg_pins[i].pin);
    }
    seg_digits_off();

    /* 再切换到推挽输出 */
    std_gpio_struct_init(&init);
    init.mode = GPIO_MODE_OUTPUT;
    init.pull = GPIO_NOPULL;
    init.output_type = GPIO_OUTPUT_PUSHPULL;

    for (i = 0U; i < 8U; i++)
    {
        init.pin = seg_pins[i].pin;
        std_gpio_init(seg_pins[i].port, &init);
    }

    for (i = 0U; i < 4U; i++)
    {
        init.pin = seg_digits[i].pin;
        std_gpio_init(seg_digits[i].port, &init);
    }

    /* 清显示缓存 */
    for (i = 0U; i < 4U; i++)
    {
        seg_buffer[i] = SEG_PATTERN_BLANK;
    }
    seg_dp_mask = 0U;

    /* 静态线程（无堆模式） */
    result = rt_thread_init(&seg_thread, "seg",
                            seg_thread_entry, RT_NULL,
                            seg_stack, sizeof(seg_stack),
                            SEG_THREAD_PRIORITY, SEG_THREAD_TIMESLICE);
    if (result == RT_EOK)
    {
        rt_thread_startup(&seg_thread);
    }

    return result;
}

/**
* @brief  清空显示（四位全灭）
* @retval 无
*/
void bsp_seg_clear(void)
{
    const uint8_t blank[4] =
    {
        SEG_PATTERN_BLANK, SEG_PATTERN_BLANK, SEG_PATTERN_BLANK, SEG_PATTERN_BLANK
    };

    seg_commit(blank, 0U);
}

/**
* @brief  显示一个十进制数（自动消隐前导零，可指定小数点）
* @param  value 显示值，范围 -999 ~ 9999；超出范围显示 "----"
* @param  dp_mask 小数点掩码，bit0~bit3 对应第 0~3 位
* @retval 无
* @note   不使用浮点：需要小数时由调用者先放大并自行处理小数点。
*/
void bsp_seg_show_number_dp(int32_t value, uint8_t dp_mask)
{
    uint8_t digits[4];
    const uint8_t dashes[4] = { BSP_SEG_DASH_DIGIT, BSP_SEG_DASH_DIGIT,
                                BSP_SEG_DASH_DIGIT, BSP_SEG_DASH_DIGIT };
    uint32_t magnitude;
    bool negative = (value < 0);
    uint8_t i;

    if ((value > 9999) || (value < -999))
    {
        bsp_seg_show_digits(dashes, dp_mask);
        return;
    }

    magnitude = negative ? (uint32_t)(-value) : (uint32_t)value;

    digits[3] = (uint8_t)(magnitude % 10U);
    magnitude /= 10U;
    digits[2] = (uint8_t)(magnitude % 10U);
    magnitude /= 10U;
    digits[1] = (uint8_t)(magnitude % 10U);
    magnitude /= 10U;
    digits[0] = (uint8_t)(magnitude % 10U);

    /* 消隐前导零（至少保留个位） */
    i = 0U;
    while ((i < 3U) && (digits[i] == 0U))
    {
        digits[i] = BSP_SEG_BLANK_DIGIT;
        i++;
    }

    /* 负数：把负号放在最左侧有效数字之前 */
    if (negative)
    {
        i = 0U;
        while ((i < 4U) && (digits[i] == BSP_SEG_BLANK_DIGIT))
        {
            i++;
        }

        if ((i > 0U) && (i < 4U))
        {
            digits[i - 1U] = BSP_SEG_DASH_DIGIT;    /* 负号 */
        }
    }

    bsp_seg_show_digits(digits, dp_mask);
}

/**
* @brief  显示一个十进制数（无小数点）
* @param  value 显示值，范围 -999 ~ 9999；超出范围显示 "----"
* @retval 无
*/
void bsp_seg_show_number(int32_t value)
{
    bsp_seg_show_number_dp(value, 0U);
}

/**
* @brief  按固定小数位把数值格式化为 4 位数字与小数点掩码
* @param  value    显示值，已按 10^decimals 放大；范围 0 ~ 9999
* @param  decimals 小数位数 0~3
* @param  digits   输出：4 位数字，BSP_SEG_BLANK_DIGIT 表示空位
* @param  dp_mask  输出：小数点掩码
* @retval true=格式化成功；false=参数越界或整数部分超出 4 位
*/
static bool seg_format_fixed(int32_t value, uint8_t decimals, uint8_t digits[4], uint8_t *dp_mask)
{
    uint8_t i;
    uint8_t low_pos;
    uint32_t magnitude;

    if ((value < 0) || (value > 9999) || (decimals > 3U) || (dp_mask == RT_NULL))
    {
        return false;
    }

    magnitude = (uint32_t)value;

    for (i = 0U; i < 4U; i++)
    {
        digits[i] = BSP_SEG_BLANK_DIGIT;
    }

    /* 先填小数位（右对齐），再填整数位 */
    for (i = 0U; i < decimals; i++)
    {
        digits[3U - i] = (uint8_t)(magnitude % 10U);
        magnitude /= 10U;
    }

    low_pos = (uint8_t)(3U - decimals);                 /* 整数部分最低位的位置 */
    digits[low_pos] = (uint8_t)(magnitude % 10U);       /* 至少保留一位整数位（含 0） */
    magnitude /= 10U;

    for (i = low_pos; (magnitude > 0U) && (i > 0U); )
    {
        i--;
        digits[i] = (uint8_t)(magnitude % 10U);
        magnitude /= 10U;
    }

    if (magnitude > 0U)
    {
        return false;
    }

    /* 小数点落在整数部分最低位的右侧 */
    *dp_mask = (decimals > 0U) ? (uint8_t)(1U << low_pos) : 0U;

    return true;
}

/**
* @brief  按固定小数位显示非负数，并可消隐指定显示位
* @param  value    显示值，已按 10^decimals 放大；范围 0 ~ 9999
* @param  decimals 小数位数 0~3
* @param  blank_mask 消隐掩码，bit0~bit3 对应显示位 0~3；置位的位不显示
* @retval 无
* @note   供标定页做“选中位闪烁”使用；小数点掩码保持原值，消隐数字时小数点仍可见。
*         负值或超出 4 位可表示范围时显示 "----"。
*/
void bsp_seg_show_number_fixed_mask(int32_t value, uint8_t decimals, uint8_t blank_mask)
{
    uint8_t digits[4];
    uint8_t dp_mask;
    uint8_t i;

    if (!seg_format_fixed(value, decimals, digits, &dp_mask))
    {
        const uint8_t dashes[4] = { BSP_SEG_DASH_DIGIT, BSP_SEG_DASH_DIGIT,
                                    BSP_SEG_DASH_DIGIT, BSP_SEG_DASH_DIGIT };
        bsp_seg_show_digits(dashes, 0U);
        return;
    }

    for (i = 0U; i < 4U; i++)
    {
        if ((blank_mask & (uint8_t)(1U << i)) != 0U)
        {
            digits[i] = BSP_SEG_BLANK_DIGIT;
        }
    }

    bsp_seg_show_digits(digits, dp_mask);
}

/**
* @brief  按固定小数位显示非负数，并让指定显示位闪烁
* @param  value    显示值，已按 10^decimals 放大；范围 0 ~ 9999
* @param  decimals 小数位数 0~3
* @param  digit    闪烁位，0~3（0=最左位，3=最右位）
* @param  blink_on true=显示该位；false=消隐该位
* @retval 无
* @note   供参数页/标定页选位编辑使用。选中位当前为空（前导零被消隐）时，
*         blink_on 用 0 显示该位，保证操作员能看到当前选中的位置；
*         选中位有数字时正常显示/消隐。小数点掩码保持原值。
*/
void bsp_seg_show_number_fixed_edit(int32_t value, uint8_t decimals, uint8_t digit, bool blink_on)
{
    uint8_t digits[4];
    uint8_t dp_mask;

    if (!seg_format_fixed(value, decimals, digits, &dp_mask))
    {
        const uint8_t dashes[4] = { BSP_SEG_DASH_DIGIT, BSP_SEG_DASH_DIGIT,
                                    BSP_SEG_DASH_DIGIT, BSP_SEG_DASH_DIGIT };
        bsp_seg_show_digits(dashes, 0U);
        return;
    }

    digit &= 0x03U;

    if (blink_on)
    {
        if (digits[digit] == BSP_SEG_BLANK_DIGIT)
        {
            digits[digit] = 0U;         /* 空白高位补 0，保证选中位可见 */
        }
    }
    else
    {
        digits[digit] = BSP_SEG_BLANK_DIGIT;
        /* 小数点落在该位时一并消隐，避免消隐相只剩一个悬空的小数点 */
        dp_mask = (uint8_t)(dp_mask & (uint8_t)~(1U << digit));
    }

    bsp_seg_show_digits(digits, dp_mask);
}

/**
* @brief  按固定小数位显示非负数（整数部分至少保留一位 0）
* @param  value    显示值，已按 10^decimals 放大；范围 0 ~ 9999
* @param  decimals 小数位数 0~3
* @retval 无
* @note   与 bsp_seg_show_number_dp 的区别：不做前导零消隐，整数部分不足时补一位 0，
*         因此 24/decimals=2 显示 "0.24"、240 显示 "2.40"、2400 显示 "24.00"。
*         负值或超出 4 位可表示范围时显示 "----"，由调用方自行夹紧。
*/
void bsp_seg_show_number_fixed(int32_t value, uint8_t decimals)
{
    bsp_seg_show_number_fixed_mask(value, decimals, 0U);
}

/**
* @brief  直接写入四位显示内容
* @param  digits 四位数字，0~9；BSP_SEG_BLANK_DIGIT 表示消隐；0xFE 表示负号
* @param  dp_mask 小数点掩码，bit0~bit3 对应第 0~3 位
* @retval 无
* @note   通过关中断整体更新缓存，避免扫描线程读到半新半旧的显示内容。
*/
void bsp_seg_show_digits(const uint8_t digits[4], uint8_t dp_mask)
{
    uint8_t patterns[4];
    uint8_t i;

    if (digits == RT_NULL)
    {
        return;
    }

    for (i = 0U; i < 4U; i++)
    {
        if (digits[i] < 10U)
        {
            patterns[i] = seg_font[digits[i]];
        }
        else if (digits[i] == BSP_SEG_DASH_DIGIT)
        {
            patterns[i] = SEG_PATTERN_DASH;
        }
        else
        {
            patterns[i] = SEG_PATTERN_BLANK;
        }
    }

    seg_commit(patterns, dp_mask);
}

/**
* @brief  显示四位 ASCII 文本（用于菜单参数编号、标定点字母、保存结果等）
* @param  text 恰好 4 个字符，不需要以 '\0' 结尾；
*              支持 0~9、P/p、E/e、A/a、B/b、C/c、-、空格，其他字符消隐
* @param  dp_mask 小数点掩码，bit0~bit3 对应第 0~3 位
* @retval 无
*/
void bsp_seg_show_text(const char text[4], uint8_t dp_mask)
{
    uint8_t patterns[4];
    uint8_t i;

    if (text == RT_NULL)
    {
        return;
    }

    for (i = 0U; i < 4U; i++)
    {
        patterns[i] = seg_char_pattern(text[i]);
    }

    seg_commit(patterns, dp_mask);
}
