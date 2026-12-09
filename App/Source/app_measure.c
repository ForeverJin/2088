/************************************************************************************************/
/**
* @file               app_measure.c
* @author             2088 Project
* @brief              测量处理层实现：一阶低通滤波、压力/重量换算、P1 显示单位与 P2 小数位换算。
*                     内部压力统一 kPa；P1/P2 只在输出显示值时起作用。
*
**************************************************************************************************
* @attention
* 滤波用 Q16 定点实现，避免 FPU 依赖（Cortex-M0+ 无 FPU）：
*   alpha_q16 = (Ts << 16) / (Ts + P17 × 20)
*   filt_q16 += (输入_q16 - filt_q16) × alpha_q16 >> 16
* 乘积最大约 4.3e13，必须用 int64_t 中间量。P17 = 0 时 alpha = 65536，等价直通。
*
* 重量公式见 app_measure.h 文件头。压力、面积、缸数、倍率连乘同样超过 32 位，统一用 int64_t。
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
#define MEASURE_P17_MAX                 (999L)      /* 与菜单上限一致，防止时间常数溢出 */
#define MEASURE_P17_UNIT_MS             (20L)       /* 说明书：P17 单位为 20 ms */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  P1 单位换算系数（0 位小数时的整数倍率）
* @note   value = pressure × mul / div × 10^P2（四舍五入）。pressure 的单位是 kPa，
*         因此 div/mul 就是“一个 kPa 等于多少个该单位”；P2 是面板小数位（0~2），
*         小数位越多，面板主值（5 位）能表示的量程越小。
*/
typedef struct
{
    int32_t mul;
    int32_t div;
} measure_unit_factor_t;

/*-------------------------------------------variables------------------------------------------*/
static const measure_unit_factor_t s_unit_factors[PARAM_UNIT_COUNT] =
{
    { 1,        1000 },     /* 0 MPa：整数 MPa = pressure / 1000 */
    { 1,        1 },        /* 1 kPa：pressure 本身 */
    { 1019716,  10000 },    /* 2 mmH2O：×101.9716，超过 99999 后钳位 */
    { 1450377,  10000000 }, /* 3 psi：×0.1450377，满量程 14502 */
};

static int32_t s_filter_q16 = 0;                    /* 滤波状态（Q16，单位 kPa） */
static bool    s_filter_valid = false;              /* 是否已建立滤波状态 */
static app_measure_t s_last_measure;                /* 最近一次处理结果（供日志服务读取） */
static volatile int32_t s_last_weight = 0;          /* 最近一次重量（0.01 t，与 P9 无关） */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  发布处理结果快照
* @param  result 本次结果
* @retval 无
* @note   关中断整体拷贝，避免日志服务读到半新半旧的字段；临界区内只有一次结构体赋值。
*/
static void measure_publish(const app_measure_t *result)
{
    rt_base_t level = rt_hw_interrupt_disable();

    s_last_measure = *result;

    rt_hw_interrupt_enable(level);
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
* @brief  计算当前 P17 对应的一阶低通系数
* @param  param 参数工作副本
* @retval uint32_t alpha，Q16 定点；65536 表示不滤波
*/
static uint32_t measure_alpha_q16(const dps_param_t *param)
{
    int32_t p17 = param->filter_time;
    uint32_t tau_ms;

    if (p17 <= 0)
    {
        return (uint32_t)MEASURE_Q16_ONE;
    }

    if (p17 > MEASURE_P17_MAX)
    {
        p17 = MEASURE_P17_MAX;
    }

    tau_ms = (uint32_t)p17 * (uint32_t)MEASURE_P17_UNIT_MS;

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
    out->raw = 0;
    out->decimals = (uint8_t)APP_MEASURE_DECIMALS;
    out->valid = false;
    out->saturated = saturated;
    s_last_weight = 0;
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

    /* 断开期间不复用旧滤波状态：重新连上时从第一个有效采样起步，避免长时间拖尾 */
    app_measure_reset();
    measure_fill_invalid(out, false);
    measure_publish(out);
}

/**
* @brief  按 P2 小数位缩放并钳位一个内部量（允许负值）
* @param  value        待显示值（压力 kPa / 重量 0.01 t）
* @param  mul          单位换算倍率（0 位小数时）
* @param  div          单位换算除数
* @param  decimals     P2 面板小数位（0~2，越界夹紧）
* @param  out_decimals 输出：实际小数位
* @retval int32_t      换算后的整数值；绝对值超过面板主值 5 位范围时钳到 ±99999
* @note   公式 value = round(value_centi × mul / div × 10^decimals)，负数按绝对值四舍五入。
*         小数位越多量程越小：kPa/psi/mmH2O 设 1~2 位时满量程会钳在 99999。
*/
static int32_t measure_scale_value(int32_t value, int32_t mul, int32_t div,
                                   int32_t decimals, uint8_t *out_decimals)
{
    static const int32_t s_pow10[PARAM_DECIMAL_MAX + 1] = { 1, 10, 100 };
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
    if (scaled < -APP_MEASURE_UNIT_VALUE_MAX)
    {
        scaled = -APP_MEASURE_UNIT_VALUE_MAX;
    }

    return (int32_t)scaled;
}

/**
* @brief  measure_scale_value() 的逆运算：显示值 → 内部压力（kPa）
* @param  value    显示整数（允许负值）
* @param  mul      单位换算倍率（0 位小数时）
* @param  div      单位换算除数
* @param  decimals P2 面板小数位（0~2，越界夹紧）
* @retval int32_t  压力，kPa；结果钳位到 ±SENSOR_PRESSURE_MAX
*/
static int32_t measure_unscale_value(int32_t value, int32_t mul, int32_t div, int32_t decimals)
{
    static const int32_t s_pow10[PARAM_DECIMAL_MAX + 1] = { 1, 10, 100 };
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
* @brief  取 P1 单位对应的换算系数
* @param  unit P1 单位代码（越界回落 MPa）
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
* @brief  把内部压力（kPa）换算成 P1 单位、P2 小数位的显示值
* @param  pressure 压力，kPa（允许负值，供 P3 手动补偿使用）
* @param  unit     P1 单位代码（PARAM_UNIT_*）
* @param  decimals P2 面板小数位（0~2）
* @param  out_decimals 输出：实际小数位
* @retval int32_t  换算后的整数值；绝对值超过 99999 时钳位
* @note   非法单位代码回落到 MPa，保证旧 Flash 数据或越界写入不会显示乱码。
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
* @brief  把 P1 单位、P2 小数位的显示值换算回内部压力（kPa）
* @param  value    显示整数（允许负值）
* @param  unit     P1 单位代码（PARAM_UNIT_*）
* @param  decimals P2 面板小数位（0~2）
* @retval int32_t  压力，kPa；结果钳位到 ±SENSOR_PRESSURE_MAX
*/
int32_t app_measure_display_to_pressure(int32_t value, int32_t unit, int32_t decimals)
{
    const measure_unit_factor_t *factor = measure_unit_factor(unit);

    return measure_unscale_value(value, factor->mul, factor->div, decimals);
}

/**
* @brief  处理一次成功采样
* @param  sample 传感器结果
* @param  param  参数工作副本
* @param  out    输出结果
* @retval 无
* @note   未标定（calibrated=false）时输出无效结果并清空滤波状态，避免把无效段平滑进来。
*/
void app_measure_update(const sensor_value_t *sample, const dps_param_t *param, app_measure_t *out)
{
    int32_t pressure;
    uint32_t alpha;
    int64_t diff_q16;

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

    pressure = sample->pressure;
    if (pressure < 0)
    {
        pressure = 0;
    }
    if (pressure > APP_MEASURE_VALUE_MAX)
    {
        pressure = APP_MEASURE_VALUE_MAX;
    }

    /* 一阶低通：首次有效采样直接建立状态，之后按 alpha 收敛 */
    if (!s_filter_valid)
    {
        s_filter_q16 = (int32_t)((uint32_t)pressure << 16);
        s_filter_valid = true;
    }
    else
    {
        alpha = measure_alpha_q16(param);
        if (alpha < (uint32_t)MEASURE_Q16_ONE)
        {
            diff_q16 = ((int64_t)pressure << 16) - (int64_t)s_filter_q16;
            s_filter_q16 += (int32_t)((diff_q16 * (int64_t)alpha) >> 16);
        }
        else
        {
            s_filter_q16 = (int32_t)((uint32_t)pressure << 16);
        }
    }

    out->pressure = (int32_t)(((int64_t)s_filter_q16 + MEASURE_Q16_HALF) >> 16);
    if (out->pressure < 0)
    {
        out->pressure = 0;
    }
    if (out->pressure > APP_MEASURE_VALUE_MAX)
    {
        out->pressure = APP_MEASURE_VALUE_MAX;
    }

    if (param->display_mode == 1)
    {
        /* 重量：P2 同样决定面板小数位（内部仍是 0.01 t） */
        out->value = measure_scale_value(app_measure_pressure_to_weight(out->pressure, param),
                                         1, 100, param->decimal_point, &out->decimals);
    }
    else
    {
        /* P1/P2 只影响这里的显示值；out->pressure 始终是 kPa，日志/485 在各自模块换算 */
        out->value = app_measure_pressure_to_display(out->pressure, param->pressure_unit,
                                                     param->decimal_point, &out->decimals);
    }

    /* 重量快照与 P9 无关：日志行和 485 寄存器都要“当前重量”，
     * 在这里算好，避免日志服务/485 线程再跑一遍 int64 除法。 */
    s_last_weight = app_measure_pressure_to_weight(out->pressure, param);

    out->valid = true;
    out->saturated = sample->saturated;
    out->raw = sample->raw;

    measure_publish(out);
}

/**
* @brief  取最近一次重量（与 P9 无关）
* @retval int32_t 重量，0.01 t；未标定/未配置时 0
* @note   由测量线程在 app_measure_update() 里更新，32 位读写原子，任意线程可读。
*/
int32_t app_measure_last_weight(void)
{
    return s_last_weight;
}

/**
* @brief  压力换算为重量
* @param  pressure 压力，kPa
* @param  param    参数工作副本
* @retval int32_t  重量，0.01 t；未配置或结果为负时 0
*/
int32_t app_measure_pressure_to_weight(int32_t pressure, const dps_param_t *param)
{
    int64_t mass_kg;
    int64_t weight_kg;
    int64_t weight_001t;
    int32_t diameter;
    int32_t count;
    int32_t ratio;

    if ((param == RT_NULL) || (pressure <= 0))
    {
        return 0;
    }

    diameter = param->cylinder_diameter_mm;
    count = param->cylinder_count;
    ratio = param->elevator_accel_ratio;

    /* P10/P11/P12 任一为 0 视为重量换算未配置 */
    if ((diameter <= 0) || (count <= 0) || (ratio <= 0))
    {
        return 0;
    }

    mass_kg = ((int64_t)pressure * diameter * diameter * count) / APP_WEIGHT_KG_DIVISOR;
    weight_kg = (mass_kg * ratio) / APP_WEIGHT_RATIO_SCALE - param->platform_weight;

    if (weight_kg <= 0)
    {
        return 0;
    }

    weight_001t = weight_kg / 10;

    if (weight_001t > APP_MEASURE_WEIGHT_MAX)
    {
        weight_001t = APP_MEASURE_WEIGHT_MAX;
    }

    return (int32_t)weight_001t;
}
