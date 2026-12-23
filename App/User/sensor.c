

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <rthw.h>
#include "sensor.h"

/*-------------------------------------------variables------------------------------------------*/
static const sensor_ops_t *s_ops = RT_NULL;         /* 已绑定的后端 */
static volatile int32_t    s_last_raw = 0;          /* 最近一次原始值 */
static volatile int32_t    s_last_pressure = 0;     /* 最近一次换算压力（未减 PV 清零零点） */
static volatile rt_tick_t  s_last_tick = 0;         /* 最近一次原始值的时间戳 */
static volatile bool       s_has_sample = false;    /* 是否已经有过一次成功读取 */
static volatile bool       s_last_pressure_valid = false; /* 最近一次压力是否已标定 */
static volatile int16_t    s_temperature = 0;       /* 最近一次温度，0.1 ℃（GX1832 有效范围 -550~1250） */
static volatile rt_tick_t  s_temp_tick = 0;         /* 温度更新时间戳 */
static volatile bool       s_temp_valid = false;    /* 温度是否有效 */
static int32_t             s_last_pga = -1;         /* 已应用到后端的 PGA（-1=未应用） */

/*-------------------------------------------functions------------------------------------------*/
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
    s_last_pressure = 0;
    s_last_pressure_valid = false;
    s_last_tick = 0U;
    s_temperature = 0;
    s_temp_tick = 0U;
    s_temp_valid = false;
    s_last_pga = -1;                                    /* 下次采样重新下发 PGA */

    if (ops->init() != 0)
    {
        s_ops = RT_NULL;
        return SENSOR_ERR_NOT_INIT;
    }

    return SENSOR_OK;
}

/**
* @brief  按曲面模型把原始值换算为压力（内部 kPa，未减 PV 清零零点）
* @param  raw        原始值
* @param  param      参数工作副本
* @param  calibrated 输出：模型是否有效（可为 NULL）
* @param  saturated  输出：是否处于降级/外推状态（可为 NULL）
* @retval int32_t    压力，kPa；模型无效或反解失败时返回 0
* @note   n>1 且温度失效时用标定温度范围的中心代入（t_hat=0），读数失去温补但保持有效，
*         并用 saturated 标出降级。本函数不访问总线、不读写 Flash。
*/
static int32_t sensor_pressure_from_raw(int32_t raw, const dps_param_t *param,
                                        bool *calibrated, bool *saturated)
{
    sensor_cal_model_t model;
    int32_t t_01c = 0;
    int32_t pressure = 0;
    bool temp_lost = false;
    bool extrapolated = false;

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

    sensor_cal_model_load(param, &model);
    if (!sensor_cal_model_is_valid(&model))
    {
        return 0;
    }

    temp_lost = (model.n > 1U) && !sensor_get_temperature(&t_01c);
    if (temp_lost)
    {
        t_01c = model.t_center;
    }

    if (sensor_cal_eval(&model, raw, t_01c, &pressure, &extrapolated) != SENSOR_CAL_OK)
    {
        return 0;
    }

    if (calibrated != RT_NULL)
    {
        *calibrated = true;
    }
    if (saturated != RT_NULL)
    {
        *saturated = extrapolated || temp_lost;
    }

    return pressure;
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

    /* PGA 改变后由测量线程（唯一 SPI 读者）重新写 AFE_CFG1；失败下次再试 */
    if ((s_ops->set_gain != RT_NULL) && (param->pga != s_last_pga))
    {
        if (s_ops->set_gain(param->pga) == 0)
        {
            s_last_pga = param->pga;
        }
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
    value->pressure = sensor_pressure_from_raw(raw, param, &value->calibrated, &value->saturated);

    /* 未减零点的压力快照：PV 清零（面板 / 485）都用它，避免在别的线程里重跑浮点换算 */
    level = rt_hw_interrupt_disable();
    s_last_pressure = value->pressure;
    s_last_pressure_valid = value->calibrated;
    rt_hw_interrupt_enable(level);

    /* 零点（PV 清零）：换算结果整体平移（参考工程 CalPressur - DIFF）。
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
* @brief  取最近一次换算压力（未减 PV 清零零点）
* @param  pressure 输出，kPa
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NO_SAMPLE
* @note   与 sensor_get_last_raw() 同一份样本、同一个过期窗口（SENSOR_RAW_STALE_MS）。
*         给 PV 清零用：DIFF = 当前压力（不再减旧零点），与面板 PV 清零的口径一致。
*         关中断快照，可在任意线程调用。
*/
sensor_status_t sensor_get_last_pressure(int32_t *pressure)
{
    rt_base_t level;
    int32_t value;
    rt_tick_t sample_tick;
    bool valid;

    if (pressure == RT_NULL)
    {
        return SENSOR_ERR_PARAM;
    }

    level = rt_hw_interrupt_disable();
    value = s_last_pressure;
    sample_tick = s_last_tick;
    valid = s_has_sample && s_last_pressure_valid;
    rt_hw_interrupt_enable(level);

    if (!valid)
    {
        return SENSOR_ERR_NO_SAMPLE;
    }

    if ((rt_tick_t)(rt_tick_get() - sample_tick) >
        rt_tick_from_millisecond((rt_int32_t)SENSOR_RAW_STALE_MS))
    {
        return SENSOR_ERR_NO_SAMPLE;
    }

    *pressure = value;

    return SENSOR_OK;
}

/**
* @brief  更新当前温度（供 GX1832 温度驱动调用）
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
/**
* @brief  判断标定模型是否可用
* @param  param 参数工作副本
* @retval true=已标定（模型有效），false=未标定
*/
bool sensor_calibration_valid(const dps_param_t *param)
{
    sensor_cal_model_t model;

    if (param == RT_NULL)
    {
        return false;
    }

    sensor_cal_model_load(param, &model);
    return sensor_cal_model_is_valid(&model);
}
