/************************************************************************************************/
/**
* @file               sensor.c
* @author             2088 Project
* @brief              压力传感器抽象层实现：后端分发、原始值缓存、三点标定换算。
*
*                     DPS_USING_SENSOR_FIT=1 时先尝试 sensor_cal.c 的曲面模型：
*                       - 模型有效 → 由 raw、t 反解压力（n=1 时不使用温度）；
*                       - n>1 且温度失效 → 用标定温度范围的中心 t_center 代入，读数保持有效，
*                         saturated 置位标出降级（不回退三点：只做过温度补偿标定的设备
*                         没有三点数据）；
*                       - 模型无效/反解失败 → 回退下面的三点分段线性。
*                     温度为 0.1 ℃，由 sensor_temp.c 的 PT100 驱动调用 sensor_set_temperature()
*                     更新；超过 SENSOR_TEMP_STALE_MS 未更新视为无效。
*
**************************************************************************************************
* @attention
* 换算公式（分段线性，原始值允许随压力上升或下降，与量产参考工程一致）：
*   第 0 段：P = p0 + (raw - r0) * (p1 - p0) / (r1 - r0)
*   第 1 段：P = p1 + (raw - r1) * (p2 - p1) / (r2 - r1)
*   raw 低于 r0 / 高于 r2 时不夹紧，用最近一段的斜率外推，并把 saturated 置 1
*   （saturated 仅表示“已超出三点标定跨度”，供日志观察，不改变压力值）。
*   除法按带符号四舍五入取整（对应参考工程 CalPressur 的取整方式）。
*   sensor_read() 在换算结果上再减去 param->zero_offset（P98 零点，单位 0.01 MPa）。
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
static volatile int32_t    s_temperature = 0;       /* 最近一次温度，0.1 ℃ */
static volatile rt_tick_t  s_temp_tick = 0;         /* 温度更新时间戳 */
static volatile bool       s_temp_valid = false;    /* 温度是否有效 */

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
    s_temperature = 0;
    s_temp_tick = 0U;
    s_temp_valid = false;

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

    /* P98 零点：换算结果整体平移（参考工程 CalPressur - DIFF）。
     * zero_offset 是单个 int32，Cortex-M0+ 上读写原子，无需额外临界区。 */
    if (value->calibrated)
    {
        value->pressure -= param->zero_offset;
    }

    return SENSOR_OK;
}

/**
* @brief  取最近一次原始值（标定采样用）
* @param  raw 输出
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NO_SAMPLE
*/
sensor_status_t sensor_get_last_raw_with_tick(int32_t *raw, rt_tick_t *tick)
{
    rt_base_t level;
    int32_t value;
    rt_tick_t sample_tick;
    bool has_sample;

    if (raw == RT_NULL)
    {
        return SENSOR_ERR_PARAM;
    }

    level = rt_hw_interrupt_disable();
    value = s_last_raw;
    sample_tick = s_last_tick;
    has_sample = s_has_sample;
    rt_hw_interrupt_enable(level);

    if (!has_sample)
    {
        return SENSOR_ERR_NO_SAMPLE;
    }

    if ((rt_tick_t)(rt_tick_get() - sample_tick) >
        rt_tick_from_millisecond((rt_int32_t)SENSOR_RAW_STALE_MS))
    {
        return SENSOR_ERR_NO_SAMPLE;
    }

    *raw = value;
    if (tick != RT_NULL)
    {
        *tick = sample_tick;
    }

    return SENSOR_OK;
}

/**
* @brief  取最近一次原始值（标定采样用）
* @param  raw 输出
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NO_SAMPLE
*/
sensor_status_t sensor_get_last_raw(int32_t *raw)
{
    return sensor_get_last_raw_with_tick(raw, RT_NULL);
}

/**
* @brief  更新当前温度（供 NTC/PT100 温度驱动调用）
* @param  t_01c 温度，0.1 ℃
* @param  valid true=有效；false=传感器故障
* @retval 无
* @note   任意线程可调用；关中断更新三个字段，避免读到半新半旧的值。
*/
void sensor_set_temperature(int32_t t_01c, bool valid)
{
    rt_base_t level = rt_hw_interrupt_disable();

    s_temperature = t_01c;
    s_temp_tick = rt_tick_get();
    s_temp_valid = valid;

    rt_hw_interrupt_enable(level);
}

/**
* @brief  取当前温度及其更新节拍
* @param  t_01c 输出：温度，0.1 ℃
* @param  tick  输出：该值更新时的系统节拍（可为 RT_NULL）
* @retval true=有效；false=无温度源、故障或超时
* @note   关中断整体读取三个字段，避免读到半新半旧的值；节拍供标定接口层判别新样本。
*/
bool sensor_get_temperature_with_tick(int32_t *t_01c, rt_tick_t *tick)
{
    rt_base_t level;
    int32_t value;
    rt_tick_t sample_tick;
    bool valid;

    if (t_01c == RT_NULL)
    {
        return false;
    }

    level = rt_hw_interrupt_disable();
    value = s_temperature;
    sample_tick = s_temp_tick;
    valid = s_temp_valid;
    rt_hw_interrupt_enable(level);

    if (!valid)
    {
        return false;
    }

    if ((rt_tick_t)(rt_tick_get() - sample_tick) >
        rt_tick_from_millisecond((rt_int32_t)SENSOR_TEMP_STALE_MS))
    {
        return false;
    }

    *t_01c = value;
    if (tick != RT_NULL)
    {
        *tick = sample_tick;
    }

    return true;
}

/**
* @brief  取当前温度
* @param  t_01c 输出：温度，0.1 ℃
* @retval true=有效；false=无温度源、故障或超时
*/
bool sensor_get_temperature(int32_t *t_01c)
{
    return sensor_get_temperature_with_tick(t_01c, RT_NULL);
}

#if DPS_USING_SENSOR_FIT
/**
* @brief  从参数工作副本加载曲面模型（关中断快照）
* @param  param 参数工作副本
* @param  model 输出：模型
* @retval 无
* @note   菜单线程写参数、测量线程读参数，15 个字段需整体一致。
*/
void sensor_cal_model_load(const dps_param_t *param, sensor_cal_model_t *model)
{
    rt_base_t level;
    uint8_t a;
    uint8_t b;

    if ((param == RT_NULL) || (model == RT_NULL))
    {
        return;
    }

    level = rt_hw_interrupt_disable();

    model->m = (uint8_t)param->cal_model_m;
    model->n = (uint8_t)param->cal_model_n;
    model->p_center = param->cal_p_center;
    model->p_half = param->cal_p_half;
    model->t_center = param->cal_t_center;
    model->t_half = param->cal_t_half;

    for (a = 0U; a < 3U; a++)
    {
        for (b = 0U; b < 3U; b++)
        {
            model->c[a][b] = param->cal_c[a][b];
        }
    }

    rt_hw_interrupt_enable(level);
}

/**
* @brief  把曲面模型写入参数工作副本（关中断写入，不落 Flash）
* @param  param 参数工作副本
* @param  model 模型
* @retval 无
* @note   写入后由调用方执行 param_save()。
*/
void sensor_cal_model_store(dps_param_t *param, const sensor_cal_model_t *model)
{
    rt_base_t level;
    uint8_t a;
    uint8_t b;

    if ((param == RT_NULL) || (model == RT_NULL))
    {
        return;
    }

    level = rt_hw_interrupt_disable();

    param->cal_model_m = (int32_t)model->m;
    param->cal_model_n = (int32_t)model->n;
    param->cal_p_center = model->p_center;
    param->cal_p_half = model->p_half;
    param->cal_t_center = model->t_center;
    param->cal_t_half = model->t_half;

    for (a = 0U; a < 3U; a++)
    {
        for (b = 0U; b < 3U; b++)
        {
            param->cal_c[a][b] = model->c[a][b];
        }
    }

    rt_hw_interrupt_enable(level);
}
#endif /* DPS_USING_SENSOR_FIT */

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

#if DPS_USING_SENSOR_FIT
    {
        sensor_cal_model_t model;

        /* 模型有效即可用：n>1 的模型在温度失效时按标定温度范围的中心换算，不依赖温度 */
        sensor_cal_model_load(param, &model);
        if (sensor_cal_model_is_valid(&model))
        {
            return true;
        }
    }
#endif

    sensor_cal_snapshot(param, raw, pressure);

    return sensor_calibration_valid_arrays(raw, pressure);
}

/**
* @brief  带符号四舍五入的整数除法（分母可为负）
* @param  numerator   分子
* @param  denominator 分母（非 0）
* @retval int32_t 商；.5 向远离 0 的方向取整
* @note   对应参考工程 CalPressur() 的取整方式，先把分母取正，避免负数除法的方向歧义。
*/
static int32_t sensor_round_div(int64_t numerator, int32_t denominator)
{
    int64_t den = (int64_t)denominator;

    if (den == 0)
    {
        return 0;
    }

    if (den < 0)
    {
        numerator = -numerator;
        den = -den;
    }

    if (numerator >= 0)
    {
        return (int32_t)((numerator + (den / 2)) / den);
    }

    return (int32_t)((numerator - (den / 2)) / den);
}

/**
* @brief  按三点标定把原始值换算为压力（分段线性，范围外按最近段斜率外推）
* @param  raw        原始值
* @param  param      参数工作副本
* @param  calibrated 输出：标定是否有效（可为 NULL）
* @param  saturated  输出：原始值是否超出三点标定跨度（已外推，可为 NULL）
* @retval int32_t    压力，0.01 MPa；标定无效时返回 0
* @note   不再把越界值夹紧到端点，与量产参考工程 CalPressur() 的外推行为一致。
*         越界时 saturated 置 true，仅用于日志观察。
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

#if DPS_USING_SENSOR_FIT
    {
        sensor_cal_model_t model;
        int32_t t_01c = 0;
        int32_t model_pressure = 0;
        bool temp_lost = false;
        bool extrapolated = false;

        sensor_cal_model_load(param, &model);

        /* 曲面模型优先。n>1 且温度失效时不回退三点：只做过温度补偿标定的设备没有三点
         * 数据，回退会让读数变成无效；改用标定温度范围的中心代入（t̂=0），读数失去温补
         * 但保持有效，并用 saturated 标出降级。模型无效或反解失败才回退三点分段线性。 */
        if (sensor_cal_model_is_valid(&model))
        {
            temp_lost = (model.n > 1U) && !sensor_get_temperature(&t_01c);
            if (temp_lost)
            {
                t_01c = model.t_center;
            }

            if (sensor_cal_eval(&model, raw, t_01c, &model_pressure, &extrapolated) == SENSOR_CAL_OK)
            {
                if (calibrated != RT_NULL)
                {
                    *calibrated = true;
                }
                if (saturated != RT_NULL)
                {
                    *saturated = extrapolated || temp_lost;
                }

                return model_pressure;
            }
        }
    }
#endif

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

    /* 超出三点标定跨度：只置饱和标志，压力仍按最近一段斜率外推（参考工程行为） */
    if ((rising && ((raw < r[0]) || (raw > r[2]))) ||
        (!rising && ((raw > r[0]) || (raw < r[2]))))
    {
        if (saturated != RT_NULL)
        {
            *saturated = true;
        }
    }

    if (raw == r[0])
    {
        return p[0];
    }
    if (raw == r[2])
    {
        return p[2];
    }

    /* 选择 raw 所在的段：上升取 raw<r1 为第 0 段；下降取 raw>r1 为第 0 段。
     * 越界时同样落到最近的一段，从而按该段斜率外推。 */
    seg = (rising ? (raw < r[1]) : (raw > r[1])) ? 0U : 1U;

    numerator = (int64_t)(raw - r[seg]) * (int64_t)(p[seg + 1U] - p[seg]);
    denominator = r[seg + 1U] - r[seg];
    pressure = p[seg] + sensor_round_div(numerator, denominator);

    return pressure;
}
