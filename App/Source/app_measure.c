/************************************************************************************************/
/**
* @file               app_measure.c
* @author             Digital Pressure Switch Project
* @brief              测量处理层实现：一阶低通滤波、压力/重量换算、灵敏度换算。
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

/*-------------------------------------------variables------------------------------------------*/
static int32_t s_filter_q16 = 0;                    /* 滤波状态（Q16，单位 0.01 MPa） */
static bool    s_filter_valid = false;              /* 是否已建立滤波状态 */
static app_measure_t s_last_measure;                /* 最近一次处理结果（供日志线程读取） */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  发布处理结果快照
* @param  result 本次结果
* @retval 无
* @note   关中断整体拷贝，避免日志线程读到半新半旧的字段；临界区内只有一次结构体赋值。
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
        out->value = app_measure_pressure_to_weight(out->pressure, param);
    }
    else
    {
        out->value = out->pressure;
    }

    out->decimals = (uint8_t)APP_MEASURE_DECIMALS;
    out->valid = true;
    out->saturated = sample->saturated;
    out->raw = sample->raw;

    measure_publish(out);
}

/**
* @brief  灵敏度换算为当前工程量阈值
* @param  sens  P1 或 P2
* @param  param 参数工作副本
* @retval int32_t 阈值；≤0 表示通道关闭
* @note   压力模式：sens × 0.0024 MPa，即 ×24/100，向上取整到 0.01 MPa；
*         重量模式：sens（kg）→ 0.01 t，向上取整。
*         取整保证只要 P1/P2 非 0，通道就一定启用（最小 0.01 MPa / 10 kg）。
*/
int32_t app_measure_sensitivity(int32_t sens, const dps_param_t *param)
{
    int32_t threshold;

    if (sens <= 0)
    {
        return 0;
    }

    if (param->display_mode == 1)
    {
        threshold = (int32_t)(((int64_t)sens + 9) / 10);
    }
    else
    {
        threshold = (int32_t)(((int64_t)sens * 24 + 99) / 100);
    }

    return (threshold > 0) ? threshold : 0;
}

/**
* @brief  压力换算为重量
* @param  pressure 压力，0.01 MPa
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

    if (weight_001t > APP_MEASURE_VALUE_MAX)
    {
        weight_001t = APP_MEASURE_VALUE_MAX;
    }

    return (int32_t)weight_001t;
}
