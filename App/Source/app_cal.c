/************************************************************************************************/
/**
* @file               app_cal.c
* @author             2088 Project
* @brief              标定接口层实现：会话锁、录入校验、稳定采集步进、拟合与提交。
*
*                     本模块不建线程、不处理按键、不打印日志，前端（按键菜单、以后的 485）
*                     只负责取数和交互。接口说明与调用示例见 app_cal.h。
*
**************************************************************************************************
* @attention
* 实现要点：
*   - 只有一个会话和一个稳定窗口，都是静态的（无堆模式）；会话体约 380 B，
*     其中 sensor_cal_grid_t 占 296 B。
*   - 会话的“占用”判断关中断完成（app_cal_begin），为以后在不同线程里的前端留余地；
*     会话开启后由该前端独占，其余函数不再加锁。
*   - 稳定判定：连续 need 个新样本的极差不超过阈值。窗口按 need 取模环形写入，存满 need 个
*     后始终是最近的 need 个样本。“新样本”按时间戳判断，只接受采集开始之后的样本，
*     同一时间戳只入窗一次。
*   - 一步到位的采集（temp_capture / point_capture）是“稳定采集 + 录入校验”的组合，同样
*     是非阻塞步进：start 的错误码表示还没开始就失败，poll 返回 BUSY 表示在等。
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
#include "app_cal.h"

#if DPS_USING_SENSOR_FIT

/*-------------------------------------------defines--------------------------------------------*/
/* 稳定判定：连续 need 个新样本的极差不超过 delta 才认为稳定 */
#define APP_CAL_RAW_STABLE_COUNT         (5U)        /* 原始码：5 个新样本（约 0.5 s） */
#define APP_CAL_RAW_STABLE_DELTA         (5000)      /* 极差 ≤ 5000 计数 */
#define APP_CAL_TEMP_STABLE_COUNT        (10U)       /* 温度：10 个新样本（GX1832 每 1 s 一个） */
#define APP_CAL_TEMP_STABLE_DELTA        (10)        /* 极差 ≤ 1.0 ℃ */

#define APP_CAL_RAW_TIMEOUT_MS           (3000U)     /* 压力点采集的等待上限 */
#define APP_CAL_TEMP_TIMEOUT_MS          (1800000UL) /* 温度点采集的等待上限：恒温箱稳定可能要很久 */
#define APP_CAL_ACQUIRE_POLL_MS          (20U)       /* 阻塞封装的轮询周期 */
#define APP_CAL_MIN_TEMP_STEP            (50)        /* 相邻温度点最小间距，0.1 ℃（即 5.0 ℃） */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  标定会话（静态单实例）
*/
typedef struct
{
    sensor_cal_grid_t grid;                            /**< 标定网格 */
    int32_t           window[APP_CAL_TEMP_STABLE_COUNT]; /**< 稳定窗口（取两种源里较大的个数） */
    app_cal_fail_t    last_fail;                       /**< 最近一次失败原因 */
    app_cal_owner_t   owner;                           /**< 会话所有者 */
    app_cal_source_t  acq_source;                      /**< 当前稳定采集的数据源 */
    uint32_t          acq_timeout_ms;                  /**< 当前稳定采集的等待上限 */
    rt_tick_t         acq_start;                       /**< 当前稳定采集的开始节拍 */
    rt_tick_t         acq_last_tick;                   /**< 最近一个入窗样本的节拍 */
    uint8_t           captured;                        /**< 已录入的格点数 */
    uint8_t           temps_set;                       /**< 已录入的温度点数（温度点按下标递增录入） */
    uint8_t           pressure_set;                    /**< 已设定压力值的压力点位图 */
    uint8_t           acq_count;                       /**< 窗口内样本数 */
    uint8_t           acq_index;                       /**< 窗口写入下标 */
    uint8_t           temp_ti;                         /**< 温度点采集的目标温度下标 */
    uint8_t           point_pi;                        /**< 压力点采集的目标压力下标 */
    uint8_t           point_ti;                        /**< 压力点采集的目标温度下标 */
    bool              active;                          /**< 是否有会话 */
    bool              acq_busy;                        /**< 稳定采集是否在进行 */
    bool              temp_busy;                       /**< 温度点采集是否在进行 */
    bool              point_busy;                      /**< 压力点采集是否在进行 */
    bool              direction_known;                 /**< 原始码方向是否已确定 */
    bool              rising;                          /**< 原始码随压力上升 */
} app_cal_ctx_t;

/*-------------------------------------------variables------------------------------------------*/
/* 稳定窗口按温度采样个数定义，原始码的采样个数不能超过它（下标按 need 取模写入） */
typedef char app_cal_window_check[(APP_CAL_RAW_STABLE_COUNT <= APP_CAL_TEMP_STABLE_COUNT) ? 1 : -1];

static app_cal_ctx_t s_cal;                            /* 上电清零：无会话、last_fail = NONE */

/* 延迟拟合：485 前端只发请求，菜单线程调 app_cal_service() 真正执行
 * （sensor_cal_fit_auto 的调用链实测约 500 B 栈，通信线程只有 448 B）。
 * pending/status 由两个线程访问，原子性靠关中断与 volatile 保证（只做标志交接）。 */
static sensor_cal_model_t    s_host_model;
static int32_t               s_host_fit_err;
static sensor_cal_status_t   s_host_fit_status = SENSOR_CAL_ERR_PARAM;
static app_cal_owner_t       s_host_fit_owner = APP_CAL_OWNER_NONE;
static volatile bool         s_host_fit_pending;


/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  判断网格的一个格点是否已录入
* @param  pi 压力点下标
* @param  ti 温度点下标
* @retval true=已录入
*/
static bool app_cal_cell_captured(uint8_t pi, uint8_t ti)
{
    return ((s_cal.grid.captured[pi] & (uint8_t)(1U << ti)) != 0U);
}

/**
* @brief  判断会话是否有效且属于该前端
* @param  owner 前端
* @retval true=是该会话的所有者
*/
static bool app_cal_owned(app_cal_owner_t owner)
{
    return s_cal.active && (owner != APP_CAL_OWNER_NONE) && (s_cal.owner == owner);
}

/**
* @brief  记录失败原因并返回数据错误
* @param  fail 失败原因
* @retval APP_CAL_ERR_DATA
*/
static app_cal_status_t app_cal_reject(app_cal_fail_t fail)
{
    s_cal.last_fail = fail;

    return APP_CAL_ERR_DATA;
}

/**
* @brief  是否有采集正在进行（稳定采集、温度点采集或压力点采集）
* @retval true=正在进行
*/
static bool app_cal_stepping(void)
{
    return s_cal.acq_busy || s_cal.temp_busy || s_cal.point_busy;
}

/**
* @brief  校验某一温度行上已录入的压力点（含正在录入的下标）都已设定且严格递增
* @param  pi 正在录入的压力点下标
* @param  ti 温度点下标
* @retval APP_CAL_OK / APP_CAL_ERR_DATA
* @note   压力点是全网格共用的，所以任意一行录入时都按同一组压力值校验。
*/
static app_cal_status_t app_cal_check_pressure(uint8_t pi, uint8_t ti)
{
    int32_t last_pressure = 0;
    bool have_last = false;
    uint8_t i;

    for (i = 0U; i < s_cal.grid.p_count; i++)
    {
        if ((i == pi) || app_cal_cell_captured(i, ti))
        {
            if ((s_cal.pressure_set & (uint8_t)(1U << i)) == 0U)
            {
                return app_cal_reject(APP_CAL_FAIL_PRESSURE_UNSET);
            }
            if (have_last && (s_cal.grid.p[i] <= last_pressure))
            {
                return app_cal_reject(APP_CAL_FAIL_PRESSURE_ORDER);
            }
            last_pressure = s_cal.grid.p[i];
            have_last = true;
        }
    }

    return APP_CAL_OK;
}

/**
* @brief  校验原始码的方向与跨度：把 (pi, ti) 处按 raw 计，所有温度行内相邻的已录入点
*         必须方向一致且跨度足够
* @param  pi  正在录入的压力点下标
* @param  ti  正在录入的温度点下标
* @param  raw 正在录入的原始码
* @retval APP_CAL_OK / APP_CAL_ERR_DATA
* @note   方向由第一对录入的相邻点决定，升、降都可；此后所有行都必须与它一致。
*         通过后才更新会话里的方向。
*/
static app_cal_status_t app_cal_check_raw(uint8_t pi, uint8_t ti, int32_t raw)
{
    bool direction_known = s_cal.direction_known;
    bool rising = s_cal.rising;
    uint8_t i;
    uint8_t j;

    for (j = 0U; j < s_cal.grid.t_count; j++)
    {
        int32_t last_raw = 0;
        bool have_last = false;

        for (i = 0U; i < s_cal.grid.p_count; i++)
        {
            int32_t value;
            int32_t delta;
            int32_t span;

            if ((i == pi) && (j == ti))
            {
                value = raw;
            }
            else if (app_cal_cell_captured(i, j))
            {
                value = s_cal.grid.raw[i][j];
            }
            else
            {
                continue;
            }

            if (have_last)
            {
                delta = value - last_raw;
                span = (delta >= 0) ? delta : -delta;

                if (span < SENSOR_CAL_MIN_SPAN)
                {
                    return app_cal_reject(APP_CAL_FAIL_RAW_SPAN);
                }
                if (!direction_known)
                {
                    direction_known = true;
                    rising = (delta > 0);
                }
                else if ((delta > 0) != rising)
                {
                    return app_cal_reject(APP_CAL_FAIL_RAW_DIRECTION);
                }
            }
            last_raw = value;
            have_last = true;
        }
    }

    s_cal.direction_known = direction_known;
    s_cal.rising = rising;

    return APP_CAL_OK;
}

/**
* @brief  开启一次标定会话
* @param  owner 发起的前端
* @param  m     压力点数
* @param  n     温度点数
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_BUSY
*/
app_cal_status_t app_cal_begin(app_cal_owner_t owner, uint8_t m, uint8_t n)
{
    rt_base_t level;
    bool busy;

    if ((owner == APP_CAL_OWNER_NONE) || (m < APP_CAL_M_MIN) || (m > APP_CAL_M_MAX) ||
        (n < 1U) || (n > APP_CAL_N_MAX))
    {
        return APP_CAL_ERR_PARAM;
    }

    /* 关中断做“占用”判断：以后的前端可能在别的线程里调用 */
    level = rt_hw_interrupt_disable();
    busy = s_cal.active;
    s_cal.active = true;
    rt_hw_interrupt_enable(level);

    if (busy)
    {
        return APP_CAL_ERR_BUSY;
    }

    /* 新会话：作废上一次的延迟拟合请求与结果 */
    s_host_fit_pending = false;
    s_host_fit_owner = APP_CAL_OWNER_NONE;
    s_host_fit_status = SENSOR_CAL_ERR_PARAM;
    s_host_fit_err = -1;

    sensor_cal_grid_reset(&s_cal.grid, m, n, NULL, NULL);
    s_cal.owner = owner;
    s_cal.last_fail = APP_CAL_FAIL_NONE;
    s_cal.captured = 0U;
    s_cal.temps_set = 0U;
    s_cal.pressure_set = 0U;
    s_cal.direction_known = false;
    s_cal.rising = false;
    s_cal.temp_busy = false;
    s_cal.point_busy = false;

    return APP_CAL_OK;
}

/**
* @brief  放弃本次标定，丢弃网格并结束会话
* @param  owner 发起的前端
* @retval APP_CAL_OK / APP_CAL_ERR_STATE
*/
app_cal_status_t app_cal_abort(app_cal_owner_t owner)
{
    if ((owner == APP_CAL_OWNER_NONE) || (s_cal.active && (s_cal.owner != owner)))
    {
        return APP_CAL_ERR_STATE;
    }

    /* 由本会话的步进采集启动的等待一并停止；独立启动的采集（如 P97 取样）不动 */
    if (s_cal.temp_busy || s_cal.point_busy)
    {
        s_cal.acq_busy = false;
    }

    /* 放弃时取消本前端挂起的拟合请求 */
    if (s_host_fit_owner == owner)
    {
        s_host_fit_pending = false;
        s_host_fit_owner = APP_CAL_OWNER_NONE;
        s_host_fit_status = SENSOR_CAL_ERR_PARAM;
    }

    s_cal.active = false;
    s_cal.temp_busy = false;
    s_cal.point_busy = false;

    return APP_CAL_OK;
}

/**
* @brief  取会话概况
* @param  info 输出
* @retval 无
*/
void app_cal_get_info(app_cal_info_t *info)
{
    rt_base_t level;

    if (info == RT_NULL)
    {
        return;
    }

    level = rt_hw_interrupt_disable();
    info->active = s_cal.active;
    info->m = s_cal.grid.p_count;
    info->n = s_cal.grid.t_count;
    info->captured = s_cal.captured;
    info->complete = s_cal.active &&
                     (s_cal.captured == (uint8_t)(s_cal.grid.p_count * s_cal.grid.t_count));
    rt_hw_interrupt_enable(level);
}

/**
* @brief  只读回读标定网格
* @retval 网格指针；没有会话时返回 RT_NULL
*/
const sensor_cal_grid_t *app_cal_grid(void)
{
    return s_cal.active ? &s_cal.grid : RT_NULL;
}

/**
* @brief  设定一个压力点
* @param  owner    发起的前端
* @param  pi       压力点下标
* @param  pressure 压力，kPa
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE
*/
app_cal_status_t app_cal_set_pressure(app_cal_owner_t owner, uint8_t pi, int32_t pressure)
{
    if (!app_cal_owned(owner))
    {
        return APP_CAL_ERR_STATE;
    }
    if ((pi >= s_cal.grid.p_count) || (pressure < 0) || (pressure > SENSOR_PRESSURE_MAX))
    {
        return APP_CAL_ERR_PARAM;
    }

    s_cal.grid.p[pi] = pressure;
    s_cal.pressure_set |= (uint8_t)(1U << pi);
    s_cal.last_fail = APP_CAL_FAIL_NONE;

    return APP_CAL_OK;
}

/**
* @brief  录入一个温度点（由前端给出温度）
* @param  owner 发起的前端
* @param  ti    温度点下标
* @param  t_01c 温度，0.1 ℃
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE / APP_CAL_ERR_DATA
*/
app_cal_status_t app_cal_set_temperature(app_cal_owner_t owner, uint8_t ti, int32_t t_01c)
{
    int32_t delta;
    int32_t step;

    if (!app_cal_owned(owner))
    {
        return APP_CAL_ERR_STATE;
    }
    if ((ti >= s_cal.grid.t_count) || (ti != s_cal.temps_set))
    {
        return APP_CAL_ERR_PARAM;                     /* 温度点按下标递增录入，不能跳过或改写 */
    }

    if (ti >= 1U)
    {
        delta = t_01c - s_cal.grid.t[ti - 1U];
        step = (delta >= 0) ? delta : -delta;

        if (step < APP_CAL_MIN_TEMP_STEP)
        {
            return app_cal_reject(APP_CAL_FAIL_TEMP_STEP);
        }
        if ((ti >= 2U) && ((delta > 0) != (s_cal.grid.t[1] > s_cal.grid.t[0])))
        {
            return app_cal_reject(APP_CAL_FAIL_TEMP_ORDER);
        }
    }

    s_cal.grid.t[ti] = t_01c;
    s_cal.temps_set = (uint8_t)(ti + 1U);
    s_cal.last_fail = APP_CAL_FAIL_NONE;

    return APP_CAL_OK;
}

/**
* @brief  录入一个格点的原始码（由前端给出原始码）
* @param  owner 发起的前端
* @param  pi    压力点下标
* @param  ti    温度点下标
* @param  raw   滤波后的原始码
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE / APP_CAL_ERR_DATA
*/
app_cal_status_t app_cal_capture(app_cal_owner_t owner, uint8_t pi, uint8_t ti, int32_t raw)
{
    app_cal_status_t status;

    if (!app_cal_owned(owner))
    {
        return APP_CAL_ERR_STATE;
    }
    if ((pi >= s_cal.grid.p_count) || (ti >= s_cal.grid.t_count))
    {
        return APP_CAL_ERR_PARAM;
    }

    status = app_cal_check_pressure(pi, ti);
    if (status == APP_CAL_OK)
    {
        status = app_cal_check_raw(pi, ti, raw);
    }
    if (status != APP_CAL_OK)
    {
        return status;                               /* 不录入，已录入的数据不受影响 */
    }

    if (!app_cal_cell_captured(pi, ti))
    {
        s_cal.captured++;
    }
    sensor_cal_grid_capture(&s_cal.grid, pi, ti, raw);
    s_cal.last_fail = APP_CAL_FAIL_NONE;

    return APP_CAL_OK;
}

/**
* @brief  取最近一次失败的原因
* @retval app_cal_fail_t
*/
app_cal_fail_t app_cal_last_fail(void)
{
    return s_cal.last_fail;
}

/**
* @brief  开始一次稳定采集
* @param  src        数据源
* @param  timeout_ms 等待上限，ms
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_BUSY
*/
app_cal_status_t app_cal_acquire_start(app_cal_source_t src, uint32_t timeout_ms)
{
    if ((src != APP_CAL_SRC_RAW) && (src != APP_CAL_SRC_TEMP))
    {
        return APP_CAL_ERR_PARAM;
    }
    if (s_cal.acq_busy)
    {
        return APP_CAL_ERR_BUSY;
    }

    s_cal.acq_source = src;
    s_cal.acq_timeout_ms = timeout_ms;
    s_cal.acq_start = rt_tick_get();
    s_cal.acq_last_tick = s_cal.acq_start;
    s_cal.acq_count = 0U;
    s_cal.acq_index = 0U;
    s_cal.acq_busy = true;

    return APP_CAL_OK;
}

/**
* @brief  推进一次稳定采集
* @param  value 输出：稳定后的值
* @retval APP_CAL_OK / APP_CAL_BUSY / APP_CAL_ERR_TIMEOUT / APP_CAL_ERR_DATA / APP_CAL_ERR_STATE
*/
app_cal_status_t app_cal_acquire_poll(int32_t *value)
{
    uint8_t need;
    int32_t limit;
    int32_t sample = 0;
    rt_tick_t tick = 0;
    bool fresh;

    if (!s_cal.acq_busy)
    {
        return APP_CAL_ERR_STATE;
    }
    if (value == RT_NULL)
    {
        s_cal.acq_busy = false;
        return APP_CAL_ERR_PARAM;
    }

    if (s_cal.acq_source == APP_CAL_SRC_TEMP)
    {
        need = APP_CAL_TEMP_STABLE_COUNT;
        limit = APP_CAL_TEMP_STABLE_DELTA;
        fresh = sensor_get_temperature_with_tick(&sample, &tick);
        if (!fresh)
        {
            /* 温度失效（开路/短路/超时）：立即失败，由前端提示 */
            s_cal.acq_busy = false;
            return app_cal_reject(APP_CAL_FAIL_SOURCE);
        }
    }
    else
    {
        need = APP_CAL_RAW_STABLE_COUNT;
        limit = APP_CAL_RAW_STABLE_DELTA;
        /* 原始值过期时继续等到超时（与原 P97 取样的口径一致） */
        fresh = (sensor_get_last_raw_with_tick(&sample, &tick) == SENSOR_OK);
    }

    /* 只接受采集开始之后的新样本，同一时间戳只入窗一次 */
    if (fresh && ((rt_int32_t)(tick - s_cal.acq_start) > 0) && (tick != s_cal.acq_last_tick))
    {
        int32_t min_value = s_cal.window[0];
        int32_t max_value = s_cal.window[0];
        uint8_t i;

        s_cal.acq_last_tick = tick;
        s_cal.window[s_cal.acq_index] = sample;
        s_cal.acq_index = (uint8_t)((s_cal.acq_index + 1U) % need);
        if (s_cal.acq_count < need)
        {
            s_cal.acq_count++;
        }

        if (s_cal.acq_count >= need)
        {
            /* 存满 need 个后，窗口里始终是最近的 need 个样本 */
            for (i = 1U; i < need; i++)
            {
                if (s_cal.window[i] < min_value)
                {
                    min_value = s_cal.window[i];
                }
                if (s_cal.window[i] > max_value)
                {
                    max_value = s_cal.window[i];
                }
            }

            if ((max_value - min_value) <= limit)
            {
                s_cal.acq_busy = false;
                *value = sample;
                return APP_CAL_OK;
            }
        }
    }

    if ((rt_tick_t)(rt_tick_get() - s_cal.acq_start) >=
        rt_tick_from_millisecond((rt_int32_t)s_cal.acq_timeout_ms))
    {
        s_cal.acq_busy = false;
        return APP_CAL_ERR_TIMEOUT;
    }

    return APP_CAL_BUSY;
}

/**
* @brief  阻塞式稳定采集
* @param  src        数据源
* @param  timeout_ms 等待上限，ms
* @param  value      输出：稳定后的值
* @retval 同 app_cal_acquire_poll()
*/
app_cal_status_t app_cal_acquire_wait(app_cal_source_t src, uint32_t timeout_ms, int32_t *value)
{
    app_cal_status_t status;

    if (value == RT_NULL)
    {
        return APP_CAL_ERR_PARAM;
    }

    status = app_cal_acquire_start(src, timeout_ms);
    if (status != APP_CAL_OK)
    {
        return status;
    }

    /* 只在 BUSY 时继续：poll 一旦返回 APP_CAL_OK，采集状态已经释放，
     * 再 poll 只会得到 ERR_STATE（旧实现因此永远返回不了成功）。 */
    do
    {
        status = app_cal_acquire_poll(value);
        if (status == APP_CAL_BUSY)
        {
            rt_thread_mdelay(APP_CAL_ACQUIRE_POLL_MS);
        }
    } while (status == APP_CAL_BUSY);

    return status;
}

/**
* @brief  放弃正在进行的独立稳定采集
* @retval 无
* @note   只取消 app_cal_acquire_start() 的采集状态；会话内的步进采集由 app_cal_abort() 停止。
*/
void app_cal_acquire_cancel(void)
{
    s_cal.acq_busy = false;
}

/**
* @brief  开始采集一个温度点
* @param  owner 发起的前端
* @param  ti    温度点下标
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE / APP_CAL_ERR_BUSY
*/
app_cal_status_t app_cal_temp_capture_start(app_cal_owner_t owner, uint8_t ti)
{
    app_cal_status_t status;

    if (!app_cal_owned(owner))
    {
        return APP_CAL_ERR_STATE;
    }
    if ((ti >= s_cal.grid.t_count) || (ti != s_cal.temps_set))
    {
        return APP_CAL_ERR_PARAM;
    }
    if (app_cal_stepping())
    {
        return APP_CAL_ERR_BUSY;
    }

    status = app_cal_acquire_start(APP_CAL_SRC_TEMP, APP_CAL_TEMP_TIMEOUT_MS);
    if (status != APP_CAL_OK)
    {
        return status;
    }

    s_cal.temp_ti = ti;
    s_cal.temp_busy = true;

    return APP_CAL_OK;
}

/**
* @brief  推进温度点采集
* @retval APP_CAL_OK / APP_CAL_BUSY / APP_CAL_ERR_TIMEOUT / APP_CAL_ERR_DATA / APP_CAL_ERR_STATE
*/
app_cal_status_t app_cal_temp_capture_poll(void)
{
    int32_t t_01c = 0;
    app_cal_status_t status;

    if (!s_cal.temp_busy)
    {
        return APP_CAL_ERR_STATE;
    }

    status = app_cal_acquire_poll(&t_01c);
    if (status != APP_CAL_OK)
    {
        if (status != APP_CAL_BUSY)
        {
            s_cal.temp_busy = false;                  /* 超时或温度失效：结束本次采集 */
        }
        return status;
    }

    s_cal.temp_busy = false;

    return app_cal_set_temperature(s_cal.owner, s_cal.temp_ti, t_01c);
}

/**
* @brief  开始采集一个压力点
* @param  owner 发起的前端
* @param  pi    压力点下标
* @param  ti    温度点下标
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE / APP_CAL_ERR_BUSY / APP_CAL_ERR_DATA
*/
app_cal_status_t app_cal_point_capture_start(app_cal_owner_t owner, uint8_t pi, uint8_t ti)
{
    app_cal_status_t status;

    if (!app_cal_owned(owner))
    {
        return APP_CAL_ERR_STATE;
    }
    if ((pi >= s_cal.grid.p_count) || (ti >= s_cal.grid.t_count))
    {
        return APP_CAL_ERR_PARAM;
    }
    if (app_cal_stepping())
    {
        return APP_CAL_ERR_BUSY;
    }

    /* 采样前先查压力：没递增就不必等 3 s */
    status = app_cal_check_pressure(pi, ti);
    if (status != APP_CAL_OK)
    {
        return status;
    }

    status = app_cal_acquire_start(APP_CAL_SRC_RAW, APP_CAL_RAW_TIMEOUT_MS);
    if (status != APP_CAL_OK)
    {
        return status;
    }

    s_cal.point_pi = pi;
    s_cal.point_ti = ti;
    s_cal.point_busy = true;

    return APP_CAL_OK;
}

/**
* @brief  推进压力点采集
* @retval APP_CAL_OK / APP_CAL_BUSY / APP_CAL_ERR_TIMEOUT / APP_CAL_ERR_DATA / APP_CAL_ERR_STATE
*/
app_cal_status_t app_cal_point_capture_poll(void)
{
    int32_t raw = 0;
    app_cal_status_t status;

    if (!s_cal.point_busy)
    {
        return APP_CAL_ERR_STATE;
    }

    status = app_cal_acquire_poll(&raw);
    if (status != APP_CAL_OK)
    {
        if (status != APP_CAL_BUSY)
        {
            s_cal.point_busy = false;                 /* 超时：结束本次采集 */
        }
        return status;
    }

    s_cal.point_busy = false;

    return app_cal_capture(s_cal.owner, s_cal.point_pi, s_cal.point_ti, raw);
}

/**
* @brief  拟合当前网格
* @param  model          输出：曲面模型
* @param  max_err_001mpa 输出：最大回代误差，0.001 MPa
* @retval SENSOR_CAL_OK / 错误码
*/
sensor_cal_status_t app_cal_fit(sensor_cal_model_t *model, int32_t *max_err_001mpa)
{
    if ((model == RT_NULL) || !s_cal.active)
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    if (s_cal.captured != (uint8_t)(s_cal.grid.p_count * s_cal.grid.t_count))
    {
        s_cal.last_fail = APP_CAL_FAIL_INCOMPLETE;
        return SENSOR_CAL_ERR_DATA;
    }

    /* 降温采集时行序是降序的，先整理成升序 */
    sensor_cal_grid_sort_temperature(&s_cal.grid);

    return sensor_cal_fit_auto(&s_cal.grid, model, max_err_001mpa);
}

/**
* @brief  请求拟合（非阻塞）
* @param  owner 发起的前端
* @retval APP_CAL_OK / APP_CAL_ERR_STATE / APP_CAL_ERR_BUSY / APP_CAL_ERR_DATA
*/
app_cal_status_t app_cal_fit_request(app_cal_owner_t owner)
{
    rt_base_t level;

    if (!app_cal_owned(owner))
    {
        return APP_CAL_ERR_STATE;
    }

    level = rt_hw_interrupt_disable();
    if (s_host_fit_pending)
    {
        rt_hw_interrupt_enable(level);
        return APP_CAL_ERR_BUSY;
    }
    s_host_fit_pending = true;
    s_host_fit_owner = owner;
    s_host_fit_status = SENSOR_CAL_ERR_PARAM;          /* 未完成 */
    s_host_fit_err = -1;
    rt_hw_interrupt_enable(level);

    if (s_cal.captured != (uint8_t)(s_cal.grid.p_count * s_cal.grid.t_count))
    {
        s_cal.last_fail = APP_CAL_FAIL_INCOMPLETE;
        s_host_fit_pending = false;
        s_host_fit_owner = APP_CAL_OWNER_NONE;

        return APP_CAL_ERR_DATA;
    }

    return APP_CAL_OK;
}

/**
* @brief  执行挂起的拟合请求（菜单线程调用）
* @retval APP_CAL_OK / APP_CAL_ERR_DATA / APP_CAL_ERR_STATE
*/
app_cal_status_t app_cal_service(void)
{
    sensor_cal_status_t status;

    if (!s_host_fit_pending)
    {
        return APP_CAL_OK;
    }

    if (!s_cal.active || (s_cal.owner != s_host_fit_owner))
    {
        s_host_fit_status = SENSOR_CAL_ERR_PARAM;
        s_host_fit_pending = false;

        return APP_CAL_ERR_STATE;
    }

    status = app_cal_fit(&s_host_model, &s_host_fit_err);
    s_host_fit_status = status;
    s_host_fit_pending = false;                        /* 先写结果再清标志 */

    return (status == SENSOR_CAL_OK) ? APP_CAL_OK : APP_CAL_ERR_DATA;
}

/**
* @brief  取拟合请求的结果
* @param  owner   请求拟合的前端
* @param  model   输出：模型指针（成功时有效）
* @param  max_err 输出：最大回代误差，0.001 MPa（可为 NULL）
* @retval APP_CAL_OK / APP_CAL_BUSY / APP_CAL_ERR_DATA / APP_CAL_ERR_STATE
*/
app_cal_status_t app_cal_fit_result(app_cal_owner_t owner,
                                    const sensor_cal_model_t **model,
                                    int32_t *max_err_001mpa)
{
    if (!app_cal_owned(owner) || (s_host_fit_owner != owner))
    {
        return APP_CAL_ERR_STATE;
    }
    if (s_host_fit_pending)
    {
        return APP_CAL_BUSY;
    }
    if (s_host_fit_status != SENSOR_CAL_OK)
    {
        return APP_CAL_ERR_DATA;
    }

    if (model != RT_NULL)
    {
        *model = &s_host_model;
    }
    if (max_err_001mpa != RT_NULL)
    {
        *max_err_001mpa = s_host_fit_err;
    }

    return APP_CAL_OK;
}

/**
* @brief  提交模型：写入参数、清零零点（PV 清零值）、落盘，并结束会话
* @param  owner 发起的前端
* @param  model 模型
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY / PARAM_ERR_NO_DATA
*/
param_status_t app_cal_commit(app_cal_owner_t owner, const sensor_cal_model_t *model)
{
    dps_param_t *param;
    param_status_t status;
    rt_base_t level;

    if (!app_cal_owned(owner) || (model == RT_NULL) || !sensor_cal_model_is_valid(model))
    {
        return PARAM_ERR_NO_DATA;                     /* 不写任何参数 */
    }

    param = param_get();

    /* 模型与零点一起更新：测量线程不会读到“新模型 + 旧零点”的组合 */
    level = rt_hw_interrupt_disable();
    sensor_cal_model_store(param, model);
    /* 新标定生效后旧零点失效，一并清零（与 AdL~AdH/P96/P97 面板完成时一致） */
    param->zero_offset = 0;
    param->zero_backup_valid = 0;
    rt_hw_interrupt_enable(level);

    status = param_save();

    /* 落盘失败也结束会话：RAM 中已是新模型，本次运行仍有效（与 P97 的落盘失败行为一致）。
     * 只停止本会话启动的采集：独立启动的采集（如 P97 取样）在别的上下文里，不动。 */
    if (s_cal.temp_busy || s_cal.point_busy)
    {
        s_cal.acq_busy = false;
    }
    s_cal.active = false;
    s_cal.temp_busy = false;
    s_cal.point_busy = false;

    return status;
}

#if defined(DPS_USING_CAL_SELFTEST) && (DPS_USING_CAL_SELFTEST != 0)
/*----------------------------------------自检（合成数据）-------------------------------------*/
/**
* @brief  自检用的合成原始码：u = 100000 + 8000·p̂ + 500·p̂² + (2000 + 300·p̂)·t̂
* @param  p 压力点，kPa
* @param  t 温度点，0.1 ℃
* @retval int32_t 原始码（整数）
* @note   p ∈ {0, 25, 50, 75, 99.99} MPa 对应 p̂ ≈ -1 ~ 1，t ∈ {-40, 20, 80} ℃ 对应 t̂ = -1 / 0 / 1。
*/
static int32_t app_cal_selftest_raw(int32_t p, int32_t t)
{
    float pn = ((float)p - 50000.0f) / 50000.0f;
    float tn = ((float)t - 200.0f) / 600.0f;
    float u = 100000.0f + (8000.0f * pn) + (500.0f * pn * pn) +
              ((2000.0f + (300.0f * pn)) * tn);

    return (int32_t)((u >= 0.0f) ? (u + 0.5f) : (u - 0.5f));
}

/**
* @brief  接口层自检：按上位机前端的用法走一遍接口
* @retval 无
* @note   温度和原始码都显式给出，不让设备采样；不调用 app_cal_commit()，不写 Flash。
*         依次验证：会话锁与所有者、温度点间距与次序、未录满不能拟合、原始码方向与
*         跨度、压力点递增、降序温度行的整理、拟合与反解、放弃后会话释放。
*/
void app_cal_selftest(void)
{
    static const int32_t p_points[5] = { 0, 25000, 50000, 75000, SENSOR_PRESSURE_MAX };
    static const int32_t t_points[3] = { 800, 200, -400 };     /* 降序录入 */
    static sensor_cal_model_t model;
    const sensor_cal_grid_t *grid;
    app_cal_info_t info;
    sensor_cal_status_t fit_status = SENSOR_CAL_ERR_PARAM;
    int32_t max_err = -1;
    int32_t pressure = 0;
    bool extrapolated = true;
    bool pass = true;
    uint8_t i;
    uint8_t j;

    /* 会话锁与所有者 */
    if ((app_cal_begin(APP_CAL_OWNER_MENU, 5U, 3U) != APP_CAL_OK) ||
        (app_cal_begin(APP_CAL_OWNER_HOST, 3U, 2U) != APP_CAL_ERR_BUSY) ||
        (app_cal_set_pressure(APP_CAL_OWNER_HOST, 0U, 0) != APP_CAL_ERR_STATE))
    {
        pass = false;
    }

    for (i = 0U; i < 5U; i++)
    {
        if (app_cal_set_pressure(APP_CAL_OWNER_MENU, i, p_points[i]) != APP_CAL_OK)
        {
            pass = false;
        }
    }

    /* 温度点：降序可接受；间距不足、方向反复被拒 */
    if ((app_cal_set_temperature(APP_CAL_OWNER_MENU, 0U, 800) != APP_CAL_OK) ||
        (app_cal_set_temperature(APP_CAL_OWNER_MENU, 1U, 790) != APP_CAL_ERR_DATA) ||
        (app_cal_last_fail() != APP_CAL_FAIL_TEMP_STEP) ||
        (app_cal_set_temperature(APP_CAL_OWNER_MENU, 1U, 200) != APP_CAL_OK) ||
        (app_cal_set_temperature(APP_CAL_OWNER_MENU, 2U, 300) != APP_CAL_ERR_DATA) ||
        (app_cal_last_fail() != APP_CAL_FAIL_TEMP_ORDER) ||
        (app_cal_set_temperature(APP_CAL_OWNER_MENU, 2U, -400) != APP_CAL_OK))
    {
        pass = false;
    }

    /* 未录满不能拟合 */
    if ((app_cal_fit(&model, &max_err) != SENSOR_CAL_ERR_DATA) ||
        (app_cal_last_fail() != APP_CAL_FAIL_INCOMPLETE))
    {
        pass = false;
    }

    /* 原始码：先用一对合法点确定方向，再验证方向相反、跨度不足的点被拒且不录入 */
    if ((app_cal_capture(APP_CAL_OWNER_MENU, 0U, 0U, app_cal_selftest_raw(p_points[0], 800)) != APP_CAL_OK) ||
        (app_cal_capture(APP_CAL_OWNER_MENU, 1U, 0U, app_cal_selftest_raw(p_points[1], 800)) != APP_CAL_OK) ||
        (app_cal_capture(APP_CAL_OWNER_MENU, 2U, 0U,
                         app_cal_selftest_raw(p_points[1], 800) - 2000) != APP_CAL_ERR_DATA) ||
        (app_cal_last_fail() != APP_CAL_FAIL_RAW_DIRECTION) ||
        (app_cal_capture(APP_CAL_OWNER_MENU, 2U, 0U,
                         app_cal_selftest_raw(p_points[1], 800) + 500) != APP_CAL_ERR_DATA) ||
        (app_cal_last_fail() != APP_CAL_FAIL_RAW_SPAN))
    {
        pass = false;
    }

    /* 此时只录入了 2/15 个格点：会话必须仍在进行，且网格必须尚未录满 */
    app_cal_get_info(&info);
    if (!info.active || info.complete || (info.captured != 2U) || (info.m != 5U) || (info.n != 3U))
    {
        pass = false;
    }

    for (j = 0U; j < 3U; j++)
    {
        for (i = 0U; i < 5U; i++)
        {
            if (app_cal_capture(APP_CAL_OWNER_MENU, i, j, app_cal_selftest_raw(p_points[i], t_points[j])) !=
                APP_CAL_OK)
            {
                pass = false;
            }
        }
    }

    /* 压力点没有递增：已经录满的行也会被拦下 */
    if ((app_cal_set_pressure(APP_CAL_OWNER_MENU, 3U, 100) != APP_CAL_OK) ||
        (app_cal_capture(APP_CAL_OWNER_MENU, 4U, 0U, app_cal_selftest_raw(p_points[4], 800)) != APP_CAL_ERR_DATA) ||
        (app_cal_last_fail() != APP_CAL_FAIL_PRESSURE_ORDER))
    {
        pass = false;
    }
    (void)app_cal_set_pressure(APP_CAL_OWNER_MENU, 3U, p_points[3]);

    app_cal_get_info(&info);
    if (!info.complete || (info.captured != 15U))
    {
        pass = false;
    }

    /* 拟合：3 个温度点、3 个压力系数，高阶优先应选 (3,3)；降序录入的温度行整理成升序 */
    fit_status = app_cal_fit(&model, &max_err);
    if ((fit_status != SENSOR_CAL_OK) || (max_err > 100) || (model.m != 3U) || (model.n != 3U))
    {
        pass = false;
    }
    else
    {
        grid = app_cal_grid();
        if ((grid == RT_NULL) || (grid->t[0] != -400) || (grid->t[1] != 200) || (grid->t[2] != 800))
        {
            pass = false;
        }

        for (j = 0U; (j < 3U) && pass; j++)
        {
            for (i = 0U; (i < 5U) && pass; i++)
            {
                if ((grid == RT_NULL) ||
                    (sensor_cal_eval(&model, grid->raw[i][j], grid->t[j],
                                     &pressure, &extrapolated) != SENSOR_CAL_OK) ||
                    extrapolated ||
                    (pressure < (p_points[i] - 1)) || (pressure > (p_points[i] + 1)))
                {
                    pass = false;
                }
            }
        }
    }

    /* 放弃：别的前端不能替它放弃，放弃后会话释放 */
    if ((app_cal_abort(APP_CAL_OWNER_HOST) != APP_CAL_ERR_STATE) ||
        (app_cal_abort(APP_CAL_OWNER_MENU) != APP_CAL_OK) ||
        (app_cal_grid() != RT_NULL))
    {
        pass = false;
    }

    app_cal_get_info(&info);
    if (info.active)
    {
        pass = false;
    }

    rt_kprintf("cal api: %s fit=%d m=%u n=%u err=%d\r\n",
               pass ? "PASS" : "FAIL", (int)fit_status,
               (unsigned int)model.m, (unsigned int)model.n, (int)max_err);
}
#endif /* DPS_USING_CAL_SELFTEST */

#endif /* DPS_USING_SENSOR_FIT */
