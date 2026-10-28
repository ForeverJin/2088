/************************************************************************************************/
/**
* @file               sensor.c
* @author             Digital Pressure Switch Project
* @brief              压力传感器抽象层实现：后端分发、原始值缓存、三点标定换算。
*
**************************************************************************************************
* @attention
* 换算公式（分段线性，原始值允许随压力上升或下降）：
*   第 0 段：P = p0 + (raw - r0) * (p1 - p0) / (r1 - r0)
*   第 1 段：P = p1 + (raw - r1) * (p2 - p1) / (r2 - r1)
*   raw 低于 r0 / 高于 r2 时夹紧到 p0 / p2 并置 saturated。
* 原始差值最大约 2^23、压力差最大 9999，乘积超出 32 位，必须用 int64_t 中间量。
*
* 并发：sensor_read() 只由测量线程调用；最近原始值用关中断快照，菜单线程只读。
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
#include "sensor.h"

/*-------------------------------------------variables------------------------------------------*/
static const sensor_ops_t *s_ops = RT_NULL;         /* 已绑定的后端 */
static volatile int32_t    s_last_raw = 0;          /* 最近一次原始值 */
static volatile rt_tick_t  s_last_tick = 0;         /* 最近一次原始值的时间戳 */
static volatile bool       s_has_sample = false;    /* 是否已经有过一次成功读取 */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  关中断快照三点标定数据
* @param  param    参数工作副本
* @param  raw      输出：三点原始值
* @param  pressure 输出：三点压力（0.01 MPa）
* @retval 无
* @note   菜单线程写、测量线程读，6 个 int32 需要整体一致；临界区只有 6 次读取。
*/
static void sensor_cal_snapshot(const dps_param_t *param, int32_t raw[SENSOR_CAL_POINTS],
                                int32_t pressure[SENSOR_CAL_POINTS])
{
    rt_base_t level;
    uint8_t i;

    level = rt_hw_interrupt_disable();
    for (i = 0U; i < SENSOR_CAL_POINTS; i++)
    {
        raw[i] = param->cal_raw[i];
        pressure[i] = param->cal_pressure[i];
    }
    rt_hw_interrupt_enable(level);
}

/**
* @brief  校验三点标定数组（不取快照，调用方已持有副本）
* @param  raw      三点原始值
* @param  pressure 三点压力
* @retval true=可用
* @note   要求：压力严格递增且在 0~SENSOR_PRESSURE_MAX 内；
*         相邻原始跨度同号（全升或全降，兼容反相传感器）且不小于 SENSOR_CAL_MIN_SPAN。
*/
bool sensor_calibration_valid_arrays(const int32_t raw[SENSOR_CAL_POINTS],
                                     const int32_t pressure[SENSOR_CAL_POINTS])
{
    int32_t step0;
    int32_t step1;
    int32_t span0;
    int32_t span1;

    if ((pressure[0] < 0) || (pressure[2] > SENSOR_PRESSURE_MAX))
    {
        return false;
    }

    if (!((pressure[0] < pressure[1]) && (pressure[1] < pressure[2])))
    {
        return false;
    }

    step0 = raw[1] - raw[0];
    step1 = raw[2] - raw[1];

    /* 必须同向且非零：全升或全降都允许，中间反复则无效 */
    if (!(((step0 > 0) && (step1 > 0)) || ((step0 < 0) && (step1 < 0))))
    {
        return false;
    }

    span0 = (step0 > 0) ? step0 : -step0;
    span1 = (step1 > 0) ? step1 : -step1;

    return ((span0 >= SENSOR_CAL_MIN_SPAN) && (span1 >= SENSOR_CAL_MIN_SPAN));
}

/**
* @brief  绑定后端并初始化传感器
* @param  ops 后端操作表
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NOT_INIT
*/
sensor_status_t sensor_init(const sensor_ops_t *ops)
{
    if ((ops == RT_NULL) || (ops->init == RT_NULL) || (ops->read_raw == RT_NULL))
    {
        return SENSOR_ERR_PARAM;
    }

    s_ops = ops;
    s_has_sample = false;
    s_last_raw = 0;
    s_last_tick = 0U;

    if (ops->init() != 0)
    {
        s_ops = RT_NULL;
        return SENSOR_ERR_NOT_INIT;
    }

    return SENSOR_OK;
}

/**
* @brief  读一次原始值并换算压力
* @param  value      输出
* @param  param      参数工作副本
* @param  timeout_ms 超时
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_TIMEOUT / SENSOR_ERR_NOT_INIT
*/
sensor_status_t sensor_read(sensor_value_t *value, const dps_param_t *param, uint32_t timeout_ms)
{
    int32_t raw = 0;
    rt_base_t level;

    if ((value == RT_NULL) || (param == RT_NULL))
    {
        return SENSOR_ERR_PARAM;
    }

    if ((s_ops == RT_NULL) || (s_ops->read_raw == RT_NULL))
    {
        return SENSOR_ERR_NOT_INIT;
    }

    if (s_ops->read_raw(&raw, timeout_ms) != 0)
    {
        value->raw = 0;
        value->pressure = 0;
        value->calibrated = false;
        value->saturated = false;
        return SENSOR_ERR_TIMEOUT;
    }

    level = rt_hw_interrupt_disable();
    s_last_raw = raw;
    s_last_tick = rt_tick_get();
    s_has_sample = true;
    rt_hw_interrupt_enable(level);

    value->raw = raw;
    value->pressure = sensor_raw_to_pressure(raw, param, &value->calibrated, &value->saturated);

    return SENSOR_OK;
}

/**
* @brief  取最近一次原始值（标定采样用）
* @param  raw 输出
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NO_SAMPLE
*/
sensor_status_t sensor_get_last_raw(int32_t *raw)
{
    rt_base_t level;
    int32_t value;
    rt_tick_t tick;
    bool has_sample;

    if (raw == RT_NULL)
    {
        return SENSOR_ERR_PARAM;
    }

    level = rt_hw_interrupt_disable();
    value = s_last_raw;
    tick = s_last_tick;
    has_sample = s_has_sample;
    rt_hw_interrupt_enable(level);

    if (!has_sample)
    {
        return SENSOR_ERR_NO_SAMPLE;
    }

    if ((rt_tick_t)(rt_tick_get() - tick) > rt_tick_from_millisecond((rt_int32_t)SENSOR_RAW_STALE_MS))
    {
        return SENSOR_ERR_NO_SAMPLE;
    }

    *raw = value;

    return SENSOR_OK;
}

/**
* @brief  判断三点标定数据是否可用
* @param  param 参数工作副本
* @retval true=可用
*/
bool sensor_calibration_valid(const dps_param_t *param)
{
    int32_t raw[SENSOR_CAL_POINTS];
    int32_t pressure[SENSOR_CAL_POINTS];

    if (param == RT_NULL)
    {
        return false;
    }

    sensor_cal_snapshot(param, raw, pressure);

    return sensor_calibration_valid_arrays(raw, pressure);
}

/**
* @brief  按三点标定把原始值换算为压力（分段线性）
* @param  raw        原始值
* @param  param      参数工作副本
* @param  calibrated 输出：标定是否有效（可为 NULL）
* @param  saturated  输出：是否被夹紧（可为 NULL）
* @retval int32_t    压力，0.01 MPa；标定无效时返回 0
*/
int32_t sensor_raw_to_pressure(int32_t raw, const dps_param_t *param,
                               bool *calibrated, bool *saturated)
{
    int32_t r[SENSOR_CAL_POINTS];
    int32_t p[SENSOR_CAL_POINTS];
    bool rising;
    uint8_t seg;
    int64_t numerator;
    int32_t denominator;
    int32_t pressure;

    if (calibrated != RT_NULL)
    {
        *calibrated = false;
    }
    if (saturated != RT_NULL)
    {
        *saturated = false;
    }

    if (param == RT_NULL)
    {
        return 0;
    }

    sensor_cal_snapshot(param, r, p);

    if (!sensor_calibration_valid_arrays(r, p))
    {
        return 0;
    }

    if (calibrated != RT_NULL)
    {
        *calibrated = true;
    }

    rising = (r[1] > r[0]);

    /* 超出标定范围：夹紧到端点。等于端点不算饱和。 */
    if ((rising && (raw < r[0])) || (!rising && (raw > r[0])))
    {
        if (saturated != RT_NULL)
        {
            *saturated = true;
        }
        return p[0];
    }

    if ((rising && (raw > r[2])) || (!rising && (raw < r[2])))
    {
        if (saturated != RT_NULL)
        {
            *saturated = true;
        }
        return p[2];
    }

    if (raw == r[0])
    {
        return p[0];
    }
    if (raw == r[2])
    {
        return p[2];
    }

    /* 选择 raw 所在的段：上升取 raw<r1 为第 0 段；下降取 raw>r1 为第 0 段 */
    seg = (rising ? (raw < r[1]) : (raw > r[1])) ? 0U : 1U;

    numerator = (int64_t)(raw - r[seg]) * (int64_t)(p[seg + 1U] - p[seg]);
    denominator = r[seg + 1U] - r[seg];
    pressure = p[seg] + (int32_t)(numerator / (int64_t)denominator);

    /* 理论上段内插值不会越界；此处兜底，避免异常数据传到显示层 */
    if (pressure < 0)
    {
        pressure = 0;
    }
    if (pressure > SENSOR_PRESSURE_MAX)
    {
        pressure = SENSOR_PRESSURE_MAX;
    }

    return pressure;
}
