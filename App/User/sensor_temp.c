

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "dps_board.h"
#include "sensor.h"
#include "sensor_temp.h"
#include "gx1832.h"

/*-------------------------------------------variables------------------------------------------*/
static bool      s_conv_pending = false;    /* 已发起转换，等待读回 */
static rt_tick_t s_conv_tick = 0;           /* 发起转换的时刻 */
static bool      s_last_valid = false;      /* 上一次更新结果 */
static bool      s_filter_ready = false;    /* IIR 是否已用首个有效值初始化 */
static int16_t   s_filtered_01c = 0;        /* IIR 状态，0.1 °C */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  带符号四舍五入的整数除法
* @param  numerator   分子
* @param  denominator 分母（正数）
* @retval int32_t 商
*/
static int32_t sensor_temp_round_div(int32_t numerator, int32_t denominator)
{
    if (numerator >= 0)
    {
        return (numerator + (denominator / 2)) / denominator;
    }

    return (numerator - (denominator / 2)) / denominator;
}

/**
* @brief  丢弃当前温度（传感器故障/无应答）
* @retval 无
*/
static void sensor_temp_invalidate(void)
{
    s_filter_ready = false;
    s_filtered_01c = 0;
    s_last_valid = false;
    sensor_set_temperature(0, false);
}

/**
* @brief  初始化 GX1832 温度采集
* @retval 无
* @note   在 sensor_init() 之后调用：sensor_init() 会清空温度状态。
*/
void sensor_temp_init(void)
{
    gx1832_init();

    s_conv_pending = false;
    s_conv_tick = 0U;
    s_last_valid = false;
    s_filter_ready = false;
    s_filtered_01c = 0;

    sensor_set_temperature(0, false);
}

/**
* @brief  推进温度采集状态机并更新传感器温度接口
* @retval true=当前温度有效，false=尚未读到有效值/传感器故障
* @note   仅测量线程调用；非阻塞，首次调用只发起转换，约 800 ms 后才有读数。
*/
bool sensor_temp_update(void)
{
    rt_tick_t now = rt_tick_get();
    int32_t temperature;

    if (!s_conv_pending)
    {
        /* 没有转换在进行：发起一次；无应答则本次直接判无效，下次 100 ms 后重试 */
        if (!gx1832_start_convert())
        {
            sensor_temp_invalidate();
            return false;
        }

        s_conv_tick = now;
        s_conv_pending = true;
        return s_last_valid;
    }

    /* 转换未完成：保持上次结果 */
    if ((rt_tick_t)(now - s_conv_tick) < rt_tick_from_millisecond((rt_int32_t)GX1832_CONV_MS))
    {
        return s_last_valid;
    }

    s_conv_pending = false;

    if (!gx1832_read_temp(&temperature))
    {
        sensor_temp_invalidate();
        return false;
    }

    if (!s_filter_ready)
    {
        s_filtered_01c = temperature;
        s_filter_ready = true;
    }
    else
    {
        s_filtered_01c = sensor_temp_round_div((s_filtered_01c * 3) + temperature, 4);
    }

    sensor_set_temperature(s_filtered_01c, true);
    s_last_valid = true;

    return true;
}
