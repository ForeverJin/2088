/************************************************************************************************/
/**
* @file               app_alarm.c
* @author             Digital Pressure Switch Project
* @brief              检测与报警层实现：E.1～E.5 判定、锁存/恢复、继电器与指示灯输出。
*
**************************************************************************************************
* @attention
* 判定时序（每 APP_MEASURE_PERIOD_MS 推进一次）：
*   条件成立 → over_ticks++（未锁存且已武装时），达到确认时间 → 置位 latched 并撤防；
*   条件消失 → over_ticks 清零、重新武装；P7=1 时同时清除 latched。
* 撤防保证“手动清除后原因仍在”不会在下一个确认周期立刻重新报警，必须等条件先消失。
*
* 状态机只由测量线程推进；菜单线程通过 app_alarm_confirm() 投递手动恢复请求。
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
#include "app_alarm.h"

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  单个报警的状态
*/
typedef struct
{
    bool     latched;                               /**< 已报警，等待恢复 */
    bool     armed;                                 /**< 条件消失后才允许再次触发 */
    uint16_t over_ticks;                            /**< 连续超限计数（测量周期） */
} alarm_state_t;

/**
* @brief  一路检测输入的基准状态
*/
typedef struct
{
    bool    baseline_valid;                         /**< 是否已建立基准 */
    int32_t baseline;                               /**< 输入接通瞬间的工程量 */
} detect_state_t;

/*-------------------------------------------variables------------------------------------------*/
/* 索引与 app_alarm_code_t 一致，0 号（NONE）不用 */
static alarm_state_t  s_alarm[APP_ALARM_CODE_NUM];
static detect_state_t s_detect[2];

static volatile bool    s_manual_request = false;   /* 菜单线程投递的手动恢复请求 */
static volatile uint8_t s_display_code = (uint8_t)APP_ALARM_NONE;
static int8_t           s_relay_coil = -1;          /* 上次写入的线圈电平，-1=未知 */
static int32_t          s_last_display_mode = -1;   /* 上次的 P9，用于切换单位时重建基准 */

/* 显示优先级：人身安全的防挤压优先，其次极限压力、超载、低压 */
static const uint8_t s_display_order[] =
{
    (uint8_t)APP_ALARM_E1,
    (uint8_t)APP_ALARM_E2,
    (uint8_t)APP_ALARM_E5,
    (uint8_t)APP_ALARM_E3,
    (uint8_t)APP_ALARM_E4,
};

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  由秒换算成测量周期数
* @param  seconds P3/P4，秒
* @retval uint16_t 周期数（0 表示无延迟）
*/
static uint16_t alarm_delay_ticks(int32_t seconds)
{
    if (seconds <= 0)
    {
        return 0U;
    }

    if (seconds > 6000)
    {
        seconds = 6000;                             /* 6000 s，远大于菜单上限 999 s */
    }

    return (uint16_t)((uint32_t)seconds * APP_ALARM_TICKS_PER_SECOND);
}

/**
* @brief  计算阈值的回差
* @param  threshold 报警阈值
* @retval int32_t 回差（至少 1）
*/
static int32_t alarm_hysteresis(int32_t threshold)
{
    int32_t hyst = threshold / APP_ALARM_HYST_DIV;

    return (hyst > 0) ? hyst : 1;
}

/**
* @brief  置位一个报警
* @param  a    报警状态
* @param  code 报警代码（打印用）
* @retval 无
*/
static void alarm_raise(alarm_state_t *a, app_alarm_code_t code)
{
    a->over_ticks = 0U;
    a->armed = false;                               /* 明确后需条件先消失才重新武装 */

    if (a->latched)
    {
        return;
    }

    a->latched = true;
    rt_kprintf("alarm: E.%d raised\r\n", (int)code);
}

/**
* @brief  清除一个报警
* @param  a    报警状态
* @param  code 报警代码（打印用）
* @retval 无
* @note   不清除 armed，由条件消失分支或下次判定决定。
*/
static void alarm_clear(alarm_state_t *a, app_alarm_code_t code)
{
    if (!a->latched)
    {
        return;
    }

    a->latched = false;
    rt_kprintf("alarm: E.%d cleared\r\n", (int)code);
}

/**
* @brief  单个报警的通用判定
* @param  code          报警代码
* @param  enabled       该报警当前是否可判定（参数为 0、输入无效等为 false）
* @param  over          触发条件成立
* @param  clear         恢复条件成立（带回差，比触发条件更严格）
* @param  confirm_ticks 需要连续成立的周期数
* @param  auto_recover  P7=1 时条件消失即清除
* @retval 无
* @note   enabled=false 视为条件不成立：计时清零、重新武装；自动恢复模式下同时清除，
*         这样关闭功能（阈值置 0）或检测输入断开时不会留下永远无法恢复的报警。
*/
static void alarm_eval(app_alarm_code_t code, bool enabled, bool over, bool clear,
                       uint16_t confirm_ticks, bool auto_recover)
{
    alarm_state_t *a = &s_alarm[(uint8_t)code];

    if (!enabled)
    {
        a->over_ticks = 0U;
        a->armed = true;

        if (auto_recover)
        {
            alarm_clear(a, code);
        }
        return;
    }

    if (over)
    {
        if (!a->latched && a->armed)
        {
            if (a->over_ticks < 0xFFFFU)
            {
                a->over_ticks++;
            }

            if (a->over_ticks >= confirm_ticks)
            {
                alarm_raise(a, code);
            }
        }
    }
    else
    {
        a->over_ticks = 0U;
    }

    if (clear)
    {
        a->armed = true;

        if (auto_recover)
        {
            alarm_clear(a, code);
        }
    }
}

/**
* @brief  维护一路检测输入的基准
* @param  channel 0=检测 1，1=检测 2
* @param  active  输入是否有效
* @param  value   当前工程量
* @retval 无
* @note   输入有效且尚无基准时立即取基准，因此上电时输入已接通也能工作；
*         输入断开后基准失效，下次接通重新取基准。
*/
static void detect_update(uint8_t channel, bool active, int32_t value)
{
    detect_state_t *d = &s_detect[channel];

    if (!active)
    {
        d->baseline_valid = false;
        return;
    }

    if (!d->baseline_valid)
    {
        d->baseline = value;
        d->baseline_valid = true;
    }
}

/**
* @brief  取走手动恢复请求
* @retval true=本次有请求
*/
static bool alarm_take_manual_request(void)
{
    rt_base_t level;
    bool pending;

    level = rt_hw_interrupt_disable();
    pending = s_manual_request;
    s_manual_request = false;
    rt_hw_interrupt_enable(level);

    return pending;
}

/**
* @brief  按当前锁存状态刷新显示码
* @retval 无
*/
static void alarm_refresh_display_code(void)
{
    uint8_t i;
    uint8_t code = (uint8_t)APP_ALARM_NONE;

    for (i = 0U; i < (uint8_t)(sizeof(s_display_order) / sizeof(s_display_order[0])); i++)
    {
        if (s_alarm[s_display_order[i]].latched)
        {
            code = s_display_order[i];
            break;
        }
    }

    s_display_code = code;
}

/**
* @brief  按报警状态驱动继电器与指示灯
* @param  param 参数工作副本（P18 极性）
* @param  in1   检测 1 输入是否有效
* @param  in2   检测 2 输入是否有效
* @retval 无
* @note   P18=0（常闭）：正常吸合、报警释放；P18=1（常开）：正常释放、报警吸合。
*/
static void alarm_apply_output(const dps_param_t *param, bool in1, bool in2)
{
    bool active = s_alarm[(uint8_t)APP_ALARM_E1].latched ||
                  s_alarm[(uint8_t)APP_ALARM_E2].latched ||
                  s_alarm[(uint8_t)APP_ALARM_E3].latched ||
                  s_alarm[(uint8_t)APP_ALARM_E4].latched ||
                  s_alarm[(uint8_t)APP_ALARM_E5].latched;
    bool coil = (param->relay_polarity == 0) ? (!active) : active;

    if ((int8_t)coil != s_relay_coil)
    {
        bsp_relay_set(coil);
        s_relay_coil = (int8_t)coil;
    }

    bsp_led_set(APP_ALARM_LED_RUN, !active);
    bsp_led_set(APP_ALARM_LED_DETECT,
                in1 || in2 ||
                s_alarm[(uint8_t)APP_ALARM_E1].latched ||
                s_alarm[(uint8_t)APP_ALARM_E2].latched);
    bsp_led_set(APP_ALARM_LED_OVERLOAD,
                s_alarm[(uint8_t)APP_ALARM_E3].latched ||
                s_alarm[(uint8_t)APP_ALARM_E5].latched);
}

/**
* @brief  初始化报警层
* @retval 无
*/
void app_alarm_init(void)
{
    const dps_param_t *param = param_get();
    uint8_t i;

    for (i = 0U; i < (uint8_t)APP_ALARM_CODE_NUM; i++)
    {
        s_alarm[i].latched = false;
        s_alarm[i].armed = true;
        s_alarm[i].over_ticks = 0U;
    }

    s_detect[0].baseline_valid = false;
    s_detect[0].baseline = 0;
    s_detect[1].baseline_valid = false;
    s_detect[1].baseline = 0;

    s_manual_request = false;
    s_display_code = (uint8_t)APP_ALARM_NONE;
    s_relay_coil = -1;
    s_last_display_mode = -1;

    /* 按 P18 建立初始输出：无报警时线圈状态取决于常闭/常开 */
    alarm_apply_output(param, bsp_input1_active(), bsp_input2_active());
}

/**
* @brief  推进报警状态机
* @param  meas  测量处理结果
* @param  param 参数工作副本
* @retval 无
*/
void app_alarm_update(const app_measure_t *meas, const dps_param_t *param)
{
    bool in1;
    bool in2;
    bool auto_recover;
    bool enabled;
    bool any_input;
    int32_t thr;
    int32_t hyst;
    int32_t deviation;
    int32_t value;
    uint8_t i;

    if ((meas == RT_NULL) || (param == RT_NULL))
    {
        return;
    }

    in1 = bsp_input1_active();
    in2 = bsp_input2_active();
    any_input = in1 || in2;
    auto_recover = (param->alarm_auto_recover != 0);
    value = meas->value;

    /* 手动恢复请求：P7=1（自动恢复）时无需人工确认，忽略 */
    if (alarm_take_manual_request() && !auto_recover)
    {
        for (i = 1U; i < (uint8_t)APP_ALARM_CODE_NUM; i++)
        {
            if (s_alarm[i].latched)
            {
                alarm_clear(&s_alarm[i], (app_alarm_code_t)i);
            }
        }
    }

    if (!meas->valid)
    {
        /* 采样无效：不建基准、不判定、不清除已锁存报警，仅复位计时 */
        s_detect[0].baseline_valid = false;
        s_detect[1].baseline_valid = false;

        for (i = 1U; i < (uint8_t)APP_ALARM_CODE_NUM; i++)
        {
            s_alarm[i].over_ticks = 0U;
        }
    }
    else
    {
        /* P9 切换会改变检测所用的工程量单位，旧基准立即失效，避免误触发 */
        if (param->display_mode != s_last_display_mode)
        {
            s_last_display_mode = param->display_mode;
            s_detect[0].baseline_valid = false;
            s_detect[1].baseline_valid = false;
            s_alarm[(uint8_t)APP_ALARM_E1].over_ticks = 0U;
            s_alarm[(uint8_t)APP_ALARM_E2].over_ticks = 0U;
        }

        detect_update(0U, in1, value);
        detect_update(1U, in2, value);

        /* E.1 上升防挤压：相对基准上升超过 P1 阈值并持续 P3 秒 */
        thr = app_measure_sensitivity(param->detect1_sensitivity, param);
        enabled = in1 && s_detect[0].baseline_valid && (thr > 0);
        deviation = value - s_detect[0].baseline;
        alarm_eval(APP_ALARM_E1, enabled, enabled && (deviation >= thr),
                   (!enabled) || (deviation < (thr - alarm_hysteresis(thr))),
                   alarm_delay_ticks(param->detect1_delay_s), auto_recover);

        /* E.2 下降防挤压：相对基准下降超过 P2 阈值并持续 P4 秒 */
        thr = app_measure_sensitivity(param->detect2_sensitivity, param);
        enabled = in2 && s_detect[1].baseline_valid && (thr > 0);
        deviation = s_detect[1].baseline - value;
        alarm_eval(APP_ALARM_E2, enabled, enabled && (deviation >= thr),
                   (!enabled) || (deviation < (thr - alarm_hysteresis(thr))),
                   alarm_delay_ticks(param->detect2_delay_s), auto_recover);

        /* E.3 超出上限（当前工程量）；阈值为 0 表示关闭 */
        enabled = (param->overload_upper > 0);
        hyst = alarm_hysteresis(param->overload_upper);
        alarm_eval(APP_ALARM_E3, enabled,
                   enabled && (value > param->overload_upper),
                   (!enabled) || (value <= (param->overload_upper - hyst)),
                   APP_ALARM_CONFIRM_TICKS, auto_recover);

        /* E.4 低于下限（当前工程量），仅在检测输入有效时判定 */
        enabled = (param->overload_lower > 0) && any_input;
        hyst = alarm_hysteresis(param->overload_lower);
        alarm_eval(APP_ALARM_E4, enabled,
                   enabled && (value < param->overload_lower),
                   (!enabled) || (value >= (param->overload_lower + hyst)),
                   APP_ALARM_CONFIRM_TICKS, auto_recover);

        /* E.5 超出极限压力：恒用压力，与 P9 无关 */
        enabled = (param->limit_pressure > 0);
        hyst = alarm_hysteresis(param->limit_pressure);
        alarm_eval(APP_ALARM_E5, enabled,
                   enabled && (meas->pressure > param->limit_pressure),
                   (!enabled) || (meas->pressure <= (param->limit_pressure - hyst)),
                   APP_ALARM_CONFIRM_TICKS, auto_recover);
    }

    alarm_refresh_display_code();
    alarm_apply_output(param, in1, in2);
}

/**
* @brief  请求手动恢复
* @retval 无
*/
void app_alarm_confirm(void)
{
    rt_base_t level;

    level = rt_hw_interrupt_disable();
    s_manual_request = true;
    rt_hw_interrupt_enable(level);
}

/**
* @brief  是否有任意报警处于锁存状态
* @retval true=有报警
*/
bool app_alarm_is_active(void)
{
    uint8_t i;

    for (i = 1U; i < (uint8_t)APP_ALARM_CODE_NUM; i++)
    {
        if (s_alarm[i].latched)
        {
            return true;
        }
    }

    return false;
}

/**
* @brief  当前应显示的报警代码
* @retval app_alarm_code_t
*/
app_alarm_code_t app_alarm_display_code(void)
{
    rt_base_t level;
    uint8_t code;

    level = rt_hw_interrupt_disable();
    code = s_display_code;
    rt_hw_interrupt_enable(level);

    return (app_alarm_code_t)code;
}
