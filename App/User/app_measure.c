/************************************************************************************************/
/**
* @file               app_measure.c
* @author             2088 Project
* @brief              测量处理层实现：COE/oFS 换算、FIL 滤波、ZrO 零满屏蔽、dAL 报警、
*                     SHO 百分比与 Unt/dot 显示换算。
*                     内部压力统一 kPa；Unt/dot 只在输出显示值时起作用。
*
**************************************************************************************************
* @attention
* 滤波用 Q16 定点实现，避免 FPU 依赖（Cortex-M0+ 无 FPU）：
*   alpha_q16 = (Ts << 16) / (Ts + tau)
*   filt_q16 += (输入_q16 - filt_q16) × alpha_q16 >> 16
* 滤波状态用 int64_t，避免 99.99 MPa（99990 kPa）× 65536 溢出 32 位。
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
#include "app_measure.h"

/*-------------------------------------------defines--------------------------------------------*/
#define MEASURE_Q16_ONE                 (65536L)
#define MEASURE_Q16_HALF                (32768L)

/* FIL 三档时间常数（ms），见 app_measure.h 文件头 */
static const int32_t s_filter_tau_ms[3] =
{
    0, 100, 500
};

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  Unt 单位换算系数（0 位小数时的整数倍率）
* @note   value = pressure × mul / div × 10^dot（四舍五入）。pressure 的单位是 kPa，
*         因此 div/mul 就是“一个 kPa 等于多少个该单位”。顺序与 PARAM_UNIT_* 一致。
*/
typedef struct
{
    int32_t mul;
    int32_t div;
} measure_unit_factor_t;

/*-------------------------------------------variables------------------------------------------*/
static const measure_unit_factor_t s_unit_factors[PARAM_UNIT_COUNT] =
{
    { 1,          1000 },       /* 0 MPa */
    { 1,          1 },          /* 1 kPa */
    { 1000,       1 },          /* 2 Pa */
    { 1,          100 },        /* 3 bar */
    { 10,         1 },          /* 4 mbar */
    { 1450377,    10000000 },   /* 5 psi：×0.1450377 */
    { 1019716,    10000000 },   /* 6 mH2O：×0.1019716 */
    { 1019716,    10000 },      /* 7 mmH2O：×101.9716 */
    { 1019716,    100000000 },  /* 8 kgf/cm2：×0.01019716 */
    { 1019716,    10000000 },   /* 9 m 水柱：同 mH2O */
    { 1019716,    10000 }       /* 10 mm 水柱：同 mmH2O */
};

static int64_t s_filter_q16 = 0;                    /* 滤波状态（Q16，单位 kPa，允许负值） */
static bool    s_filter_valid = false;              /* 是否已建立滤波状态 */
static app_measure_t s_last_measure;                /* 最近一次处理结果（供日志/485 读取） */

static const measure_unit_factor_t *measure_unit_factor(int32_t unit);

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  发布处理结果快照
* @param  result 本次结果
* @retval 无
*/
static void measure_publish(const app_measure_t *result)
{
    rt_base_t level = rt_hw_interrupt_disable();

    s_last_measure = *result;

    rt_hw_interrupt_enable(level);
}

/**
* @brief  当前是否处于超量程报警（供页面刷新节奏判断，栈开销小）
* @retval true=报警有效
* @note   关中断读取最近一次快照的 alarm；未采样/采样无效时为 false。
*/
bool app_measure_alarm_active(void)
{
    rt_base_t level;
    bool alarm;

    level = rt_hw_interrupt_disable();
    alarm = s_last_measure.alarm;
    rt_hw_interrupt_enable(level);

    return alarm;
}

/**
* @brief  取最近一次处理结果
* @param  out 输出结果
* @retval 无
*/
void app_measure_snapshot(app_measure_t *out)
{
    rt_base_t level;

    if (out == RT_NULL)
    {
        return;
    }

    level = rt_hw_interrupt_disable();
    *out = s_last_measure;
    rt_hw_interrupt_enable(level);
}

/**
* @brief  有符号四舍五入除法（编 0 舍入，负数按绝对值舍入）
* @param  num 分子
* @param  den 分母（>0）
* @retval int64_t
*/
static int64_t measure_round_div(int64_t num, int64_t den)
{
    int64_t magnitude = (num >= 0) ? num : -num;

    magnitude = (magnitude + (den / 2)) / den;
    return (num >= 0) ? magnitude : -magnitude;
}

/**
* @brief  把 int64 结果夹到压力上下限
* @param  pressure 待夹紧值
* @retval int32_t
*/
static int32_t measure_clamp_pressure(int64_t pressure)
{
    if (pressure > APP_MEASURE_VALUE_MAX)
    {
        pressure = APP_MEASURE_VALUE_MAX;
    }
    if (pressure < -((int64_t)APP_MEASURE_VALUE_MAX))
    {
        pressure = -((int64_t)APP_MEASURE_VALUE_MAX);
    }

    return (int32_t)pressure;
}

/**
* @brief  计算当前 FIL 档对应的一阶低通系数
* @param  param 参数工作副本
* @retval uint32_t alpha，Q16 定点；65536 表示不滤波
*/
static uint32_t measure_alpha_q16(const dps_param_t *param)
{
    int32_t level = param->filter_level;
    uint32_t tau_ms;

    if (level <= 0)
    {
        return (uint32_t)MEASURE_Q16_ONE;
    }
    if (level > 2)
    {
        level = 2;
    }

    tau_ms = (uint32_t)s_filter_tau_ms[level];

    return (uint32_t)(((uint32_t)APP_MEASURE_PERIOD_MS << 16) /
                      ((uint32_t)APP_MEASURE_PERIOD_MS + tau_ms));
}

/**
* @brief  清空滤波状态
* @retval 无
*/
void app_measure_reset(void)
{
    s_filter_q16 = 0;
    s_filter_valid = false;
}

/**
* @brief  填充一次无效结果
* @param  out       输出结果
* @param  saturated 是否饱和
* @retval 无
*/
static void measure_fill_invalid(app_measure_t *out, bool saturated)
{
    out->pressure = 0;
    out->value = 0;
    out->percent_permille = 0;
    out->raw = 0;
    out->decimals = (uint8_t)APP_MEASURE_DECIMALS;
    out->valid = false;
    out->saturated = saturated;
    out->alarm = false;
}

/**
* @brief  生成一次无效结果
* @param  out 输出结果
* @retval 无
*/
void app_measure_mark_invalid(app_measure_t *out)
{
    if (out == RT_NULL)
    {
        return;
    }

    app_measure_reset();
    measure_fill_invalid(out, false);
    measure_publish(out);
}

/**
* @brief  按 dot 小数位缩放并钳位一个内部量（允许负值）
* @param  value        待显示值（kPa）
* @param  mul          单位换算倍率（0 位小数时）
* @param  div          单位换算除数
* @param  decimals     dot 小数位（0~4，越界夹紧）
* @param  out_decimals 输出：实际小数位
* @retval int32_t      换算后的整数值；绝对值超过面板主值 5 位范围时钳到 ±99999
*/
static int32_t measure_scale_value(int32_t value, int32_t mul, int32_t div,
                                   int32_t decimals, uint8_t *out_decimals)
{
    static const int32_t s_pow10[PARAM_DECIMAL_MAX + 1] = { 1, 10, 100, 1000, 10000 };
    int32_t d;
    int64_t scaled;
    int64_t magnitude;

    d = decimals;
    if (d < PARAM_DECIMAL_MIN)
    {
        d = PARAM_DECIMAL_MIN;
    }
    if (d > PARAM_DECIMAL_MAX)
    {
        d = PARAM_DECIMAL_MAX;
    }

    *out_decimals = (uint8_t)d;

    scaled = (int64_t)value * mul * s_pow10[d];
    magnitude = (scaled >= 0) ? scaled : -scaled;
    magnitude = (magnitude + (div / 2)) / div;
    scaled = (value < 0) ? -magnitude : magnitude;

    if (scaled > APP_MEASURE_UNIT_VALUE_MAX)
    {
        scaled = APP_MEASURE_UNIT_VALUE_MAX;
    }
    if (scaled < APP_MEASURE_UNIT_VALUE_MIN)
    {
        scaled = APP_MEASURE_UNIT_VALUE_MIN;
    }

    return (int32_t)scaled;
}

/**
* @brief  计算当前单位/量程下允许的最大小数位
* @param  unit       Unt 单位代码
* @param  range_low  标定量程下限，kPa
* @param  range_high 标定量程上限，kPa
* @retval uint8_t    允许的最大 dot（0~4）
* @note   最大显示值按标定范围两端绝对值的较大者计算；该值换算后超过 5 位（99999）
*         就把小数位逐级降低，直到最大显示值能放下。避免超出 5 位后被显示钳位成错误值。
*/
uint8_t app_measure_dot_limit(int32_t unit, int32_t range_low, int32_t range_high)
{
    static const int32_t s_pow10[PARAM_DECIMAL_MAX + 1] = { 1, 10, 100, 1000, 10000 };
    const measure_unit_factor_t *factor = measure_unit_factor(unit);
    int64_t low = (range_low < 0) ? -(int64_t)range_low : (int64_t)range_low;
    int64_t high = (range_high < 0) ? -(int64_t)range_high : (int64_t)range_high;
    int64_t max_pressure = (low > high) ? low : high;
    uint8_t d;

    for (d = (uint8_t)PARAM_DECIMAL_MAX; d > (uint8_t)PARAM_DECIMAL_MIN; d--)
    {
        int64_t scaled = max_pressure * factor->mul * s_pow10[d];

        scaled = (scaled + (factor->div / 2)) / factor->div;
        if (scaled <= APP_MEASURE_UNIT_VALUE_MAX)
        {
            break;
        }
    }

    return d;
}

/**
* @brief  计算某单位/小数位下菜单压力输入可表示的最小/最大显示整数
* @param  unit         Unt 单位代码
* @param  decimals     dot 小数位
* @param  min_display  输出：最小显示整数
* @param  max_display  输出：最大显示整数
* @retval 无
* @note   上限按内部压力 ±SENSOR_PRESSURE_MAX 向下取整换算（不四舍五入），保证输入该值
*         换算回 kPa 时不会被钳位；再与显示范围 -19999~99999 取交集。
*/
void app_measure_display_limits(int32_t unit, int32_t decimals,
                                int32_t *min_display, int32_t *max_display)
{
    static const int32_t s_pow10[PARAM_DECIMAL_MAX + 1] = { 1, 10, 100, 1000, 10000 };
    const measure_unit_factor_t *factor = measure_unit_factor(unit);
    int32_t d = decimals;
    int64_t scaled;
    int32_t max_value;
    int32_t min_value;

    if (d < PARAM_DECIMAL_MIN)
    {
        d = PARAM_DECIMAL_MIN;
    }
    if (d > PARAM_DECIMAL_MAX)
    {
        d = PARAM_DECIMAL_MAX;
    }

    scaled = (int64_t)SENSOR_PRESSURE_MAX * factor->mul * s_pow10[d];
    scaled /= factor->div;

    if (scaled > APP_MEASURE_UNIT_VALUE_MAX)
    {
        scaled = APP_MEASURE_UNIT_VALUE_MAX;
    }
    if (scaled < -APP_MEASURE_UNIT_VALUE_MIN)
    {
        scaled = -APP_MEASURE_UNIT_VALUE_MIN;
    }

    max_value = (int32_t)scaled;
    min_value = -max_value;
    if (min_value < APP_MEASURE_UNIT_VALUE_MIN)
    {
        min_value = (int32_t)APP_MEASURE_UNIT_VALUE_MIN;
    }
    if (max_value > APP_MEASURE_UNIT_VALUE_MAX)
    {
        max_value = (int32_t)APP_MEASURE_UNIT_VALUE_MAX;
    }

    if (min_display != RT_NULL)
    {
        *min_display = min_value;
    }
    if (max_display != RT_NULL)
    {
        *max_display = max_value;
    }
}

/**
* @brief  measure_scale_value() 的逆运算：显示值 → 内部压力（kPa）
* @param  value    显示整数（允许负值）
* @param  mul      单位换算倍率（0 位小数时）
* @param  div      单位换算除数
* @param  decimals dot 面板小数位（0~4，越界夹紧）
* @retval int32_t  压力，kPa；结果钳位到 ±SENSOR_PRESSURE_MAX
*/
static int32_t measure_unscale_value(int32_t value, int32_t mul, int32_t div, int32_t decimals)
{
    static const int32_t s_pow10[PARAM_DECIMAL_MAX + 1] = { 1, 10, 100, 1000, 10000 };
    int32_t d;
    int64_t denominator;
    int64_t scaled;
    int64_t magnitude;

    d = decimals;
    if (d < PARAM_DECIMAL_MIN)
    {
        d = PARAM_DECIMAL_MIN;
    }
    if (d > PARAM_DECIMAL_MAX)
    {
        d = PARAM_DECIMAL_MAX;
    }

    denominator = (int64_t)mul * s_pow10[d];
    scaled = (int64_t)value * div;
    magnitude = (scaled >= 0) ? scaled : -scaled;
    magnitude = (magnitude + (denominator / 2)) / denominator;
    scaled = (value < 0) ? -magnitude : magnitude;

    if (scaled > SENSOR_PRESSURE_MAX)
    {
        scaled = SENSOR_PRESSURE_MAX;
    }
    if (scaled < -SENSOR_PRESSURE_MAX)
    {
        scaled = -SENSOR_PRESSURE_MAX;
    }

    return (int32_t)scaled;
}

/**
* @brief  取 Unt 单位对应的换算系数
* @param  unit Unt 单位代码（越界回落 MPa）
* @retval 换算系数
*/
static const measure_unit_factor_t *measure_unit_factor(int32_t unit)
{
    if ((unit < 0) || (unit >= (int32_t)PARAM_UNIT_COUNT))
    {
        unit = PARAM_UNIT_MPA;
    }

    return &s_unit_factors[unit];
}

/**
* @brief  把内部压力（kPa）换算成 Unt 单位、dot 小数位的显示值
* @param  pressure 压力，kPa（允许负值）
* @param  unit     Unt 单位代码（PARAM_UNIT_*）
* @param  decimals dot 小数位（0~4）
* @param  out_decimals 输出：实际小数位（可为 NULL）
* @retval int32_t  换算后的整数值；绝对值超过 99999 时钳位
*/
int32_t app_measure_pressure_to_display(int32_t pressure, int32_t unit, int32_t decimals,
                                        uint8_t *out_decimals)
{
    const measure_unit_factor_t *factor = measure_unit_factor(unit);
    uint8_t dummy;

    return measure_scale_value(pressure, factor->mul, factor->div, decimals,
                               (out_decimals != RT_NULL) ? out_decimals : &dummy);
}

/**
* @brief  把 Unt 单位、dot 小数位的显示值换算回内部压力（kPa）
* @param  value    显示整数（允许负值）
* @param  unit     Unt 单位代码（PARAM_UNIT_*）
* @param  decimals dot 小数位（0~4）
* @retval int32_t  压力，kPa；结果钳位到 ±SENSOR_PRESSURE_MAX
*/
int32_t app_measure_display_to_pressure(int32_t value, int32_t unit, int32_t decimals)
{
    const measure_unit_factor_t *factor = measure_unit_factor(unit);

    return measure_unscale_value(value, factor->mul, factor->div, decimals);
}

/**
* @brief  处理一次成功采样
* @param  sample 传感器结果（pressure 已减 zero_offset）
* @param  param  参数工作副本
* @param  out    输出结果
* @retval 无
*/
void app_measure_update(const sensor_value_t *sample, const dps_param_t *param, app_measure_t *out)
{
    int64_t pressure;
    uint32_t alpha;
    int64_t diff_q16;
    int64_t span;
    int64_t low;
    int64_t high;
    int32_t coeff;

    if ((sample == RT_NULL) || (param == RT_NULL) || (out == RT_NULL))
    {
        return;
    }

    if (!sample->calibrated)
    {
        app_measure_reset();
        measure_fill_invalid(out, sample->saturated);
        out->raw = sample->raw;
        measure_publish(out);
        return;
    }

    /* 1. COE 灵敏度修正（按 ×10000 定点），2. 加 oFS 显示偏移 */
    coeff = param->coeff_x10000;
    if ((coeff < PARAM_COEFF_X10000_MIN) || (coeff > PARAM_COEFF_X10000_MAX))
    {
        coeff = PARAM_COEFF_X10000_ONE;
    }

    pressure = measure_round_div((int64_t)sample->pressure * coeff, PARAM_COEFF_X10000_ONE);
    pressure += param->offset;
    pressure = measure_clamp_pressure(pressure);

    /* 3. FIL 一阶低通：首次有效采样直接建立状态，之后按 alpha 收敛 */
    if (!s_filter_valid)
    {
        s_filter_q16 = pressure * MEASURE_Q16_ONE;
        s_filter_valid = true;
    }
    else
    {
        alpha = measure_alpha_q16(param);
        if (alpha < (uint32_t)MEASURE_Q16_ONE)
        {
            diff_q16 = (pressure * MEASURE_Q16_ONE) - s_filter_q16;
            s_filter_q16 += (diff_q16 * (int64_t)alpha) >> 16;
        }
        else
        {
            s_filter_q16 = pressure * MEASURE_Q16_ONE;
        }
    }

    pressure = (s_filter_q16 + MEASURE_Q16_HALF) >> 16;
    pressure = measure_clamp_pressure(pressure);

    /* 4. ZrO 零满屏蔽：接近 bSL/bSH 时吸附到端点 */
    low = param->range_out_low;
    high = param->range_out_high;
    span = high - low;
    if (span < 0)
    {
        int64_t tmp = low;
        low = high;
        high = tmp;
        span = high - low;
    }

    if ((span > 0) && (param->zero_suppress > 0))
    {
        int64_t band = (span * param->zero_suppress) / 10000;   /* ZrO 0.01% → 量程 × 0.0001 */

        if ((pressure >= (low - band)) && (pressure <= (low + band)))
        {
            pressure = low;
        }
        else if ((pressure >= (high - band)) && (pressure <= (high + band)))
        {
            pressure = high;
        }
    }

    out->pressure = (int32_t)pressure;
    out->raw = sample->raw;
    out->valid = true;
    out->saturated = sample->saturated;

    /* 5. dAL 超量程报警：上限 + 量程/4、下限 - 量程/4 */
    out->alarm = false;
    if ((param->alarm_enable != 0) && (span > 0))
    {
        int64_t quarter = span / 4;

        if ((pressure > (high + quarter)) || (pressure < (low - quarter)))
        {
            out->alarm = true;
        }
    }

    /* 6. SHO 百分比：0~1000 表示 0~100.0% */
    if (span > 0)
    {
        int64_t pct = measure_round_div((pressure - low) * 1000, span);

        if (pct < 0)
        {
            pct = 0;
        }
        if (pct > 1000)
        {
            pct = 1000;
        }
        out->percent_permille = (int32_t)pct;
    }
    else
    {
        out->percent_permille = 0;
    }

    /* 7. Unt/dot 显示换算 */
    out->value = app_measure_pressure_to_display(out->pressure, param->user_unit,
                                                 param->user_dot, &out->decimals);

    measure_publish(out);
}
