/************************************************************************************************/
/**
* @file               app_menu.c
* @author             Digital Pressure Switch Project
* @brief              参数设置菜单实现（两级菜单 + 按键消抖/长按/连发 + 数码管显示）。
*
**************************************************************************************************
* @attention
* 交互状态机：
*   NORMAL   --短按SET--> SELECT(P01) --UP/DOWN--> 选择其他参数
*   SELECT   --短按CONFIRM--> EDIT（P8 保存、P98 零点清零、P99 三点标定为动作项）
*   EDIT     --UP/DOWN--> 增减 --短按CONFIRM--> 写回 RAM 并回 SELECT
*   SELECT/EDIT --长按CONFIRM(1s)--> NORMAL
*   EDIT     --短按SET--> 放弃修改回 SELECT
*   FEEDBACK --800ms--> SELECT（显示保存结果）
*
* 菜单线程是参数 RAM 的唯一写者；测量线程只读参数。
* 编辑确认只更新运行值，P8（选择态确认）才把全部参数写入 Flash。
* 动作项例外：P8 保存、P98 零点清零、P99 标定完成都会立即写入 Flash。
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
#include <stddef.h>
#include "app_menu.h"
#include "param.h"
#include "sensor.h"
#include "app_alarm.h"

/*-------------------------------------------defines--------------------------------------------*/
#define MENU_THREAD_STACK_SIZE          (384)       /* 链接器 callgraph 实测最深 252 B，留 132 B 余量 */
#define MENU_THREAD_PRIORITY            (15)        /* 低于main(10)/数码管(6)，高于app(20) */
#define MENU_THREAD_TIMESLICE           (10)
#define MENU_SCAN_PERIOD_MS             (10U)

/* 以下时间单位为 10 ms 扫描节拍 */
#define MENU_LONG_PRESS_TICKS           (100U)      /* 1000 ms */
#define MENU_REPEAT_DELAY_TICKS         (50U)       /* 按住 500 ms 后开始连发 */
#define MENU_REPEAT_PERIOD_TICKS        (10U)       /* 连发间隔 100 ms */
#define MENU_IDLE_TIMEOUT_TICKS         (3000U)     /* 无操作 30 s 退出 */
#define MENU_FEEDBACK_TICKS             (80U)       /* 保存结果提示 800 ms */
#define MENU_BLINK_TICKS                (50U)       /* 编辑态 500 ms 闪烁半周期 */

#define MENU_ITEM_FLAG_ACTION           (0x01U)     /* P8：命令项，不进入编辑 */
#define MENU_ITEM_FLAG_CALIBRATION      (0x02U)     /* P99：三点标定入口 */
#define MENU_ITEM_FLAG_ZERO             (0x04U)     /* P98：零点清零，不进入编辑 */
#define MENU_ITEM_OFFSET_NONE           (0xFFFFU)

/* 标定压力编辑：0.01 MPa 单位。按住连发超过阈值后步长从 0.10 提升到 1.00 MPa，
 * 避免 0~99.99 MPa 需要几百次按键。 */
#define MENU_CAL_STEP_SLOW              (10)        /* 0.10 MPa */
#define MENU_CAL_STEP_FAST              (100)       /* 1.00 MPa */
#define MENU_CAL_FAST_AFTER_TICKS       (20U)       /* 连发 20 次（约 2 s）后加速 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  菜单项元数据
* @note   min/max/step/decimals 是待产品确认的工程假设（说明书 Q-09 未给出范围/步长），
*         后续确认后只改本表。P5/P6 的单位随 P9 变化（0.01 MPa 或 0.01 t），
*         P16 恒为 0.01 MPa，三者统一按 2 位小数显示与编辑。
*/
typedef struct
{
    uint8_t  number;                                /**< P 编号 1~18 */
    uint16_t offset;                                /**< dps_param_t 字段偏移；动作项为 NONE */
    int32_t  min_value;                             /**< 最小值 */
    int32_t  max_value;                             /**< 最大值 */
    int32_t  step;                                  /**< 每次增减步长 */
    uint8_t  decimals;                              /**< 显示小数位 */
    uint8_t  flags;                                 /**< MENU_ITEM_FLAG_ACTION */
} menu_item_t;

/**
* @brief  菜单状态
*/
typedef enum
{
    MENU_STATE_NORMAL = 0,                          /**< 正常显示测量值 */
    MENU_STATE_SELECT,                              /**< 选择参数号 */
    MENU_STATE_EDIT,                                /**< 编辑参数值 */
    MENU_STATE_CAL_EDIT,                            /**< 编辑标定点压力并采样 */
    MENU_STATE_FEEDBACK                             /**< 显示保存结果 */
} menu_state_t;

/*-------------------------------------------variables------------------------------------------*/
#define MENU_ITEM(p, field, min, max, step, decimals) \
    { (uint8_t)(p), (uint16_t)offsetof(dps_param_t, field), (int32_t)(min), (int32_t)(max), \
      (int32_t)(step), (uint8_t)(decimals), 0U }

#define MENU_ACTION_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 1, 0U, MENU_ITEM_FLAG_ACTION }

#define MENU_CALIBRATION_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 1, 0U, MENU_ITEM_FLAG_CALIBRATION }

#define MENU_ZERO_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 1, 0U, MENU_ITEM_FLAG_ZERO }

/* P1~P18 顺序排列；P8 为保存命令；P98 为零点清零、P99 为三点标定入口（说明书之外的工程约定） */
static const menu_item_t s_menu_items[] =
{
    MENU_ITEM(1U,  detect1_sensitivity,     0, 9999, 1,  0U),   /* 比例参数；P9=1 时 kg */
    MENU_ITEM(2U,  detect2_sensitivity,     0, 9999, 1,  0U),   /* 比例参数；P9=1 时 kg */
    MENU_ITEM(3U,  detect1_delay_s,         0, 999,  1,  0U),   /* 秒 */
    MENU_ITEM(4U,  detect2_delay_s,         0, 999,  1,  0U),   /* 秒 */
    MENU_ITEM(5U,  overload_upper,          0, 9999, 10, 2U),   /* 0.01 MPa / 0.01 t，0=关闭 */
    MENU_ITEM(6U,  overload_lower,          0, 9999, 10, 2U),   /* 0.01 MPa / 0.01 t，0=关闭 */
    MENU_ITEM(7U,  alarm_auto_recover,      0, 1,    1,  0U),   /* 0=手动 1=自动 */
    MENU_ACTION_ITEM(8U),                                       /* 保存全部参数 */
    MENU_ITEM(9U,  display_mode,            0, 1,    1,  0U),   /* 0=压力 1=重量 */
    MENU_ITEM(10U, cylinder_diameter_mm,    0, 999,  1,  0U),   /* mm */
    MENU_ITEM(11U, cylinder_count,          0, 99,   1,  0U),   /* 支 */
    MENU_ITEM(12U, elevator_accel_ratio,    0, 2000, 1,  0U),   /* 千分比倍率，1000=1.0 */
    MENU_ITEM(13U, platform_weight,         0, 9999, 1,  0U),   /* 平台自重 kg */
    MENU_ITEM(14U, reserved_p14,            0, 9999, 1,  0U),   /* 保留 */
    MENU_ITEM(15U, reserved_p15,            0, 9999, 1,  0U),   /* 保留 */
    MENU_ITEM(16U, limit_pressure,          0, 9999, 10, 2U),   /* 0.01 MPa，0=关闭 */
    MENU_ITEM(17U, filter_time,             0, 999,  1,  0U),   /* ×20 ms */
    MENU_ITEM(18U, relay_polarity,          0, 1,    1,  0U),   /* 0=常闭 1=常开 */
    MENU_ZERO_ITEM(98U),                                        /* 零点清零：采集当前压力存为 DIFF */
    MENU_CALIBRATION_ITEM(99U),                                 /* 三点标定：编辑压力 + 采样 ADC */
};

#define MENU_ITEM_COUNT ((uint8_t)(sizeof(s_menu_items) / sizeof(s_menu_items[0])))

static struct rt_thread s_menu_thread;
static rt_uint8_t       s_menu_stack[MENU_THREAD_STACK_SIZE];

static menu_state_t     s_state = MENU_STATE_NORMAL;
static uint8_t          s_index = 0U;
static int32_t          s_edit_value = 0;
static uint16_t         s_state_ticks = 0U;
static uint16_t         s_blink_ticks = 0U;
static uint16_t         s_feedback_ticks = 0U;
static bool             s_blink_on = true;
static char             s_feedback_text[4] = { ' ', ' ', ' ', ' ' };

/* 正常显示值：由测量线程通过 app_menu_set_normal_value() 更新 */
static int32_t          s_normal_value = 0;
static uint8_t          s_normal_decimals = 0U;
static bool             s_normal_valid = false;

/* 三点标定：进入 P99 时从参数拷贝，全部完成后才整体写回并保存；
 * 中途取消（SET/长按/超时）丢弃局部缓冲，不破坏已有标定。 */
static uint8_t          s_cal_index = 0U;
static int32_t          s_cal_pressure[PARAM_CAL_POINTS];
static int32_t          s_cal_raw[PARAM_CAL_POINTS];
static uint16_t         s_cal_repeat_ticks = 0U;    /* UP/DOWN 连发计数，用于编辑加速 */

/* 按键长按/连发状态 */
static bool             s_confirm_wait_release = false;
static bool             s_confirm_handled = false;
static uint16_t         s_confirm_ticks = 0U;
static bool             s_up_held = false;
static bool             s_down_held = false;
static uint16_t         s_up_ticks = 0U;
static uint16_t         s_down_ticks = 0U;

/* 显示刷新标志 */
static volatile bool    s_display_dirty = true;
static uint8_t          s_shown_alarm = (uint8_t)APP_ALARM_NONE;   /* 上次显示的报警码 */

/*-------------------------------------------functions------------------------------------------*/
static int32_t *menu_field_ptr(const menu_item_t *item);
static void menu_enter_normal(void);
static void menu_enter_select(bool reset_index);
static void menu_enter_edit(void);
static void menu_enter_cal(void);
static void menu_cal_cancel(void);
static void menu_cal_confirm(void);
static void menu_cal_adjust(int32_t direction);
static void menu_show_code(bool ok, int code);
static void menu_select_next(bool log);
static void menu_select_prev(bool log);
static void menu_adjust(int32_t delta);
static void menu_handle_up_down(int32_t direction, bool log);
static void menu_confirm_short(void);
static void menu_confirm_long(void);
static void menu_do_save(void);
static void menu_do_zero(void);
static void menu_show_select(void);
static void menu_show_edit(bool on);
static void menu_show_normal(void);
static void menu_show_feedback(void);
static void menu_refresh_display(void);
static void menu_process_keys(void);
static void menu_update_state(void);
static void menu_thread_entry(void *parameter);

/**
* @brief  取得菜单项对应的参数字段指针
* @param  item 菜单项（必须不是动作项）
* @retval int32_t* 指向 param_get() 工作副本中的字段
*/
static int32_t *menu_field_ptr(const menu_item_t *item)
{
    return (int32_t *)((uint8_t *)param_get() + item->offset);
}

/**
* @brief  进入正常显示态
* @retval 无
*/
static void menu_enter_normal(void)
{
    s_state = MENU_STATE_NORMAL;
    s_state_ticks = 0U;
    s_display_dirty = true;
    rt_kprintf("menu: exit to display\r\n");
}

/**
* @brief  进入参数选择态
* @param  reset_index true=从 P1 开始（由正常显示进入时）
* @retval 无
*/
static void menu_enter_select(bool reset_index)
{
    if (reset_index)
    {
        s_index = 0U;
    }

    s_state = MENU_STATE_SELECT;
    s_state_ticks = 0U;
    s_display_dirty = true;
    rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_menu_items[s_index].number);
}

/**
* @brief  进入编辑态：把当前字段值拷到局部编辑变量
* @retval 无
* @note   字段值超出当前假设范围时先夹紧，确认后写回夹紧值。
*/
static void menu_enter_edit(void)
{
    const menu_item_t *item = &s_menu_items[s_index];
    int32_t *field = menu_field_ptr(item);

    s_edit_value = *field;
    if (s_edit_value < item->min_value)
    {
        s_edit_value = item->min_value;
    }
    if (s_edit_value > item->max_value)
    {
        s_edit_value = item->max_value;
    }

    s_state = MENU_STATE_EDIT;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
    s_blink_on = true;
    s_display_dirty = true;

    rt_kprintf("menu: edit P%02u value=%d\r\n",
               (unsigned int)item->number, (int)s_edit_value);
}

/**
* @brief  进入三点标定：把参数中的标定数据拷到局部缓冲，从第 1 点开始编辑
* @retval 无
* @note   局部缓冲保证中途取消不会破坏已有标定；第三点确认并校验通过后才整体写回。
*         已标定过的设备重新进入时直接显示上一点的标定压力，现场只需按实际压力微调。
*/
static void menu_enter_cal(void)
{
    const dps_param_t *param = param_get();
    uint8_t i;

    for (i = 0U; i < PARAM_CAL_POINTS; i++)
    {
        s_cal_pressure[i] = param->cal_pressure[i];
        s_cal_raw[i] = param->cal_raw[i];

        if (s_cal_pressure[i] < 0)
        {
            s_cal_pressure[i] = 0;
        }
        if (s_cal_pressure[i] > SENSOR_PRESSURE_MAX)
        {
            s_cal_pressure[i] = SENSOR_PRESSURE_MAX;
        }
    }

    s_cal_index = 0U;
    s_edit_value = s_cal_pressure[0];
    s_cal_repeat_ticks = 0U;
    s_state = MENU_STATE_CAL_EDIT;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
    s_blink_on = true;
    s_display_dirty = true;

    rt_kprintf("menu: calibrate point 1, pressure=%d\r\n", (int)s_edit_value);
}

/**
* @brief  取消本次标定，丢弃局部缓冲并回到 P99 选择态
* @retval 无
*/
static void menu_cal_cancel(void)
{
    rt_kprintf("menu: calibration cancelled\r\n");
    menu_enter_select(false);
}

/**
* @brief  标定编辑态按方向键：0.01 MPa 单位调整，按住连发后加速
* @param  direction >0=上，<0=下
* @retval 无
* @note   连发计数由 menu_handle_up_down 维护；每次新按下会清零，保证从慢速开始。
*/
static void menu_cal_adjust(int32_t direction)
{
    int32_t step = (s_cal_repeat_ticks >= MENU_CAL_FAST_AFTER_TICKS) ?
                   MENU_CAL_STEP_FAST : MENU_CAL_STEP_SLOW;
    int32_t next = s_edit_value + ((direction > 0) ? step : -step);

    if (next < 0)
    {
        next = 0;
    }
    if (next > SENSOR_PRESSURE_MAX)
    {
        next = SENSOR_PRESSURE_MAX;
    }

    if (next != s_edit_value)
    {
        s_edit_value = next;
        s_blink_ticks = 0U;         /* 改动后立即显示新值，避免停在消隐相位 */
        s_blink_on = true;
        s_display_dirty = true;
    }

    s_state_ticks = 0U;
}

/**
* @brief  标定编辑态确认：采样当前 ADC 作为该点原始值；第三点后校验并保存
* @retval 无
* @note   采样不访问总线，只取测量线程维护的最近原始值，避免与测量线程争用 SCK/DOUT。
*         采样失败显示 E-3；三点不自洽（压力非递增/原始值非单调）显示 E-4 且不写 RAM/Flash。
*/
static void menu_cal_confirm(void)
{
    dps_param_t *param;
    int32_t raw;
    rt_base_t level;
    uint8_t i;

    s_state_ticks = 0U;

    if (sensor_get_last_raw(&raw) != SENSOR_OK)
    {
        rt_kprintf("menu: calibrate point %u sample failed\r\n",
                   (unsigned int)(s_cal_index + 1U));
        menu_show_code(false, 3);
        return;
    }

    s_cal_pressure[s_cal_index] = s_edit_value;
    s_cal_raw[s_cal_index] = raw;

    rt_kprintf("menu: cal point %u raw=%d pressure=%d\r\n",
               (unsigned int)(s_cal_index + 1U), (int)raw, (int)s_edit_value);

    if (s_cal_index < (uint8_t)(PARAM_CAL_POINTS - 1U))
    {
        /* 自动切到下一点，直接显示该点压力并进入编辑态 */
        s_cal_index++;
        s_edit_value = s_cal_pressure[s_cal_index];
        s_cal_repeat_ticks = 0U;
        s_blink_ticks = 0U;
        s_blink_on = true;
        s_state_ticks = 0U;
        s_display_dirty = true;

        rt_kprintf("menu: calibrate point %u, pressure=%d\r\n",
                   (unsigned int)(s_cal_index + 1U), (int)s_edit_value);
        return;
    }

    if (!sensor_calibration_valid_arrays(s_cal_raw, s_cal_pressure))
    {
        rt_kprintf("menu: calibration invalid (raw monotonic / pressure increasing)\r\n");
        menu_show_code(false, 4);
        return;
    }

    param = param_get();
    level = rt_hw_interrupt_disable();
    for (i = 0U; i < PARAM_CAL_POINTS; i++)
    {
        param->cal_raw[i] = s_cal_raw[i];
        param->cal_pressure[i] = s_cal_pressure[i];
    }
    /* 新标定生效后旧零点失效，一并清零，避免与新标定叠加 */
    param->zero_offset = 0;
    rt_hw_interrupt_enable(level);

    rt_kprintf("menu: calibration complete, saving\r\n");
    menu_do_save();
}

/**
* @brief  选择下一个参数（循环）
* @param  log true=打印 RTT 日志（连发时不打印）
* @retval 无
*/
static void menu_select_next(bool log)
{
    s_index = (uint8_t)((s_index + 1U) % MENU_ITEM_COUNT);
    s_state_ticks = 0U;
    s_display_dirty = true;

    if (log)
    {
        rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_menu_items[s_index].number);
    }
}

/**
* @brief  选择上一个参数（循环）
* @param  log true=打印 RTT 日志（连发时不打印）
* @retval 无
*/
static void menu_select_prev(bool log)
{
    s_index = (uint8_t)((s_index + MENU_ITEM_COUNT - 1U) % MENU_ITEM_COUNT);
    s_state_ticks = 0U;
    s_display_dirty = true;

    if (log)
    {
        rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_menu_items[s_index].number);
    }
}

/**
* @brief  按步长调整编辑值并夹紧到 [min, max]
* @param  delta 增量（正负 step）
* @retval 无
*/
static void menu_adjust(int32_t delta)
{
    const menu_item_t *item = &s_menu_items[s_index];
    int32_t next = s_edit_value + delta;

    if (next < item->min_value)
    {
        next = item->min_value;
    }
    if (next > item->max_value)
    {
        next = item->max_value;
    }

    if (next != s_edit_value)
    {
        s_edit_value = next;
        s_blink_ticks = 0U;         /* 改动后立即显示新值，避免停在消隐相位 */
        s_blink_on = true;
        s_display_dirty = true;
    }

    s_state_ticks = 0U;
}

/**
* @brief  处理 UP/DOWN 的方向动作
* @param  direction >0=上，<0=下
* @param  log       true=打印选择日志
* @retval 无
*/
static void menu_handle_up_down(int32_t direction, bool log)
{
    const menu_item_t *item;

    s_state_ticks = 0U;

    if (s_state == MENU_STATE_SELECT)
    {
        if (direction > 0)
        {
            menu_select_next(log);
        }
        else
        {
            menu_select_prev(log);
        }
    }
    else if (s_state == MENU_STATE_EDIT)
    {
        item = &s_menu_items[s_index];
        menu_adjust((direction > 0) ? item->step : -item->step);
    }
    else if (s_state == MENU_STATE_CAL_EDIT)
    {
        /* log=true 表示本次是新按下（非连发），连发计数清零后从慢速步长开始 */
        if (log)
        {
            s_cal_repeat_ticks = 0U;
        }
        else if (s_cal_repeat_ticks < 0xFFFFU)
        {
            s_cal_repeat_ticks++;
        }

        menu_cal_adjust(direction);
    }
    else
    {
        /* NORMAL/FEEDBACK：忽略 */
    }
}

/**
* @brief  CONFIRM 短按：选择态进入编辑（P8 执行保存），编辑态写回 RAM
* @retval 无
*/
static void menu_confirm_short(void)
{
    int32_t *field;

    s_state_ticks = 0U;

    if (s_state == MENU_STATE_SELECT)
    {
        if ((s_menu_items[s_index].flags & MENU_ITEM_FLAG_ZERO) != 0U)
        {
            menu_do_zero();
        }
        else if ((s_menu_items[s_index].flags & MENU_ITEM_FLAG_CALIBRATION) != 0U)
        {
            menu_enter_cal();
        }
        else if ((s_menu_items[s_index].flags & MENU_ITEM_FLAG_ACTION) != 0U)
        {
            menu_do_save();
        }
        else
        {
            menu_enter_edit();
        }
    }
    else if (s_state == MENU_STATE_EDIT)
    {
        field = menu_field_ptr(&s_menu_items[s_index]);
        *field = s_edit_value;
        rt_kprintf("menu: set P%02u = %d\r\n",
                   (unsigned int)s_menu_items[s_index].number, (int)s_edit_value);
        menu_enter_select(false);
    }
    else if (s_state == MENU_STATE_CAL_EDIT)
    {
        menu_cal_confirm();
    }
    else if (s_state == MENU_STATE_NORMAL)
    {
        /* 正常显示态短按确认 = 手动恢复报警（P7=1 时由报警层忽略） */
        if (app_alarm_is_active())
        {
            rt_kprintf("menu: alarm manual reset\r\n");
            app_alarm_confirm();
        }
    }
    else
    {
        /* FEEDBACK：忽略 */
    }
}

/**
* @brief  CONFIRM 长按：放弃编辑并返回正常显示
* @retval 无
*/
static void menu_confirm_long(void)
{
    s_state_ticks = 0U;

    if (s_state == MENU_STATE_EDIT)
    {
        rt_kprintf("menu: cancel edit\r\n");
        menu_enter_normal();
    }
    else if (s_state == MENU_STATE_CAL_EDIT)
    {
        rt_kprintf("menu: calibration cancelled\r\n");
        menu_enter_normal();
    }
    else if (s_state == MENU_STATE_SELECT)
    {
        menu_enter_normal();
    }
    else
    {
        /* NORMAL/FEEDBACK：忽略 */
    }
}

/**
* @brief  显示操作结果并进入提示态
* @param  ok   true=成功显示 "1"
* @param  code 失败码（取绝对值，显示 "E-n"，n>9 时按 9 显示）
* @retval 无
*/
static void menu_show_code(bool ok, int code)
{
    if (ok)
    {
        s_feedback_text[0] = '1';
        s_feedback_text[1] = ' ';
        s_feedback_text[2] = ' ';
        s_feedback_text[3] = ' ';
    }
    else
    {
        if (code < 0)
        {
            code = -code;
        }
        if (code > 9)
        {
            code = 9;
        }

        s_feedback_text[0] = 'E';
        s_feedback_text[1] = '-';
        s_feedback_text[2] = (char)('0' + code);
        s_feedback_text[3] = ' ';
    }

    s_state = MENU_STATE_FEEDBACK;
    s_feedback_ticks = MENU_FEEDBACK_TICKS;
    s_state_ticks = 0U;
    s_display_dirty = true;
}

/**
* @brief  执行保存（P8 或三点标定完成）并进入结果提示态
* @retval 无
*/
static void menu_do_save(void)
{
    param_status_t status = param_save();

    if (status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_show_code(true, 0);
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)status);
        menu_show_code(false, (int)status);
    }
}

/**
* @brief  执行零点清零（P98）：采集当前压力存为 DIFF 并立即保存
* @retval 无
* @note   与量产参考工程的“密码 20/25 清零”等效：DIFF = 当前换算压力，
*         该值不减去旧零点。未标定显示 E-4，采样超时显示 E-3，保存失败沿用 E-1/E-2。
*/
static void menu_do_zero(void)
{
    dps_param_t *param = param_get();
    int32_t raw;
    int32_t pressure;
    param_status_t status;

    if (!sensor_calibration_valid(param))
    {
        rt_kprintf("menu: zero failed, not calibrated\r\n");
        menu_show_code(false, 4);
        return;
    }

    if (sensor_get_last_raw(&raw) != SENSOR_OK)
    {
        rt_kprintf("menu: zero failed, no sample\r\n");
        menu_show_code(false, 3);
        return;
    }

    /* 未减旧零点的当前压力（参考工程 DIFF = CalPressur(AD)） */
    pressure = sensor_raw_to_pressure(raw, param, RT_NULL, RT_NULL);
    param->zero_offset = pressure;
    rt_kprintf("menu: zero offset=%d\r\n", (int)pressure);

    status = param_save();
    if (status == PARAM_OK)
    {
        menu_show_code(true, 0);
    }
    else
    {
        rt_kprintf("menu: zero save failed %d\r\n", (int)status);
        menu_show_code(false, (int)status);
    }
}

/**
* @brief  显示选择态参数号（P01~P18）
* @retval 无
*/
static void menu_show_select(void)
{
    char text[4];
    uint8_t number = s_menu_items[s_index].number;

    text[0] = 'P';
    text[1] = (char)('0' + (number / 10U));
    text[2] = (char)('0' + (number % 10U));
    text[3] = ' ';

    bsp_seg_show_text(text, 0U);
}

/**
* @brief  显示编辑态数值（on=false 时全灭，实现闪烁）
* @param  on true=显示，false=消隐
* @retval 无
*/
static void menu_show_edit(bool on)
{
    if (!on)
    {
        bsp_seg_clear();
        return;
    }

    if (s_state == MENU_STATE_CAL_EDIT)
    {
        /* 标定压力按固定两位小数显示，0 显示 "0.00" */
        bsp_seg_show_number_fixed(s_edit_value, SENSOR_PRESSURE_DECIMALS);
    }
    else
    {
        bsp_seg_show_number_fixed(s_edit_value, s_menu_items[s_index].decimals);
    }
}

/**
* @brief  显示正常测量值
* @retval 无
*/
static void menu_show_normal(void)
{
    int32_t value;
    uint8_t decimals;
    bool valid;
    rt_base_t level;
    app_alarm_code_t code;
    const char invalid_text[4] = { '-', '-', '-', '-' };
    char alarm_text[4];

    /* 报警优先于测量值：显示 "E.n"（小数点放在 E 后面） */
    code = app_alarm_display_code();
    if (code != APP_ALARM_NONE)
    {
        alarm_text[0] = 'E';
        alarm_text[1] = ' ';
        alarm_text[2] = (char)('0' + (char)code);
        alarm_text[3] = ' ';
        bsp_seg_show_text(alarm_text, 0x01U);
        return;
    }

    level = rt_hw_interrupt_disable();
    value = s_normal_value;
    decimals = s_normal_decimals;
    valid = s_normal_valid;
    rt_hw_interrupt_enable(level);

    if (valid)
    {
        bsp_seg_show_number_fixed(value, decimals);
    }
    else
    {
        /* 未标定 / 采样失败：与超范围显示保持一致 */
        bsp_seg_show_text(invalid_text, 0U);
    }
}

/**
* @brief  显示保存结果（成功 "1"，失败 "E-1"/"E-2"）
* @retval 无
*/
static void menu_show_feedback(void)
{
    bsp_seg_show_text(s_feedback_text, 0U);
}

/**
* @brief  按当前状态刷新显示缓存
* @retval 无
* @note   只有状态/数值/闪烁相位/报警码变化时才写数码管缓存。
*/
static void menu_refresh_display(void)
{
    if (s_state == MENU_STATE_NORMAL)
    {
        uint8_t code = (uint8_t)app_alarm_display_code();

        if (code != s_shown_alarm)
        {
            s_shown_alarm = code;
            s_display_dirty = true;
        }
    }

    if (!s_display_dirty)
    {
        return;
    }

    s_display_dirty = false;

    switch (s_state)
    {
        case MENU_STATE_NORMAL:
            menu_show_normal();
            break;

        case MENU_STATE_SELECT:
            menu_show_select();
            break;

        case MENU_STATE_EDIT:
        case MENU_STATE_CAL_EDIT:
            menu_show_edit(s_blink_on);
            break;

        case MENU_STATE_FEEDBACK:
            menu_show_feedback();
            break;

        default:
            break;
    }
}

/**
* @brief  处理四个按键：边沿动作、UP/DOWN 连发、CONFIRM 长按/短按区分
* @retval 无
* @note   CONFIRM 按下沿不动作，释放时按按住时长决定短按；达到 1 s 先执行长按，
*         释放时不再重复触发短按。
*/
static void menu_process_keys(void)
{
    bool set_pressed = bsp_key_pressed_event(APP_MENU_KEY_SET);
    bool up_pressed = bsp_key_pressed_event(APP_MENU_KEY_UP);
    bool down_pressed = bsp_key_pressed_event(APP_MENU_KEY_DOWN);
    bool confirm_pressed = bsp_key_pressed_event(APP_MENU_KEY_CONFIRM);

    /* 提示态：消费掉所有按键事件，避免恢复后执行排队动作 */
    if (s_state == MENU_STATE_FEEDBACK)
    {
        s_confirm_wait_release = false;
        s_confirm_handled = false;
        s_confirm_ticks = 0U;
        s_up_held = false;
        s_down_held = false;
        s_up_ticks = 0U;
        s_down_ticks = 0U;
        return;
    }

    /* SET：按下沿动作 */
    if (set_pressed)
    {
        s_state_ticks = 0U;

        if (s_state == MENU_STATE_NORMAL)
        {
            rt_kprintf("menu: enter\r\n");
            menu_enter_select(true);
        }
        else if (s_state == MENU_STATE_EDIT)
        {
            rt_kprintf("menu: cancel edit\r\n");
            menu_enter_select(false);
        }
        else if (s_state == MENU_STATE_CAL_EDIT)
        {
            menu_cal_cancel();
        }
        else
        {
            /* SELECT：说明书只定义 SET 进入菜单，选择态不重复动作 */
        }
    }

    /* UP/DOWN：按下沿先动作一次 */
    if (up_pressed)
    {
        s_up_held = true;
        s_up_ticks = 0U;
        menu_handle_up_down(1, true);
    }

    if (down_pressed)
    {
        s_down_held = true;
        s_down_ticks = 0U;
        menu_handle_up_down(-1, true);
    }

    /* UP/DOWN：按住连发 */
    if (s_up_held)
    {
        if (!bsp_key_is_down(APP_MENU_KEY_UP))
        {
            s_up_held = false;
        }
        else
        {
            s_up_ticks++;
            if ((s_up_ticks >= MENU_REPEAT_DELAY_TICKS) &&
                (((s_up_ticks - MENU_REPEAT_DELAY_TICKS) % MENU_REPEAT_PERIOD_TICKS) == 0U))
            {
                menu_handle_up_down(1, false);
            }
        }
    }

    if (s_down_held)
    {
        if (!bsp_key_is_down(APP_MENU_KEY_DOWN))
        {
            s_down_held = false;
        }
        else
        {
            s_down_ticks++;
            if ((s_down_ticks >= MENU_REPEAT_DELAY_TICKS) &&
                (((s_down_ticks - MENU_REPEAT_DELAY_TICKS) % MENU_REPEAT_PERIOD_TICKS) == 0U))
            {
                menu_handle_up_down(-1, false);
            }
        }
    }

    /* CONFIRM：按下沿只记录，释放时区分短按；按住 1s 触发长按 */
    if (confirm_pressed)
    {
        s_confirm_wait_release = true;
        s_confirm_handled = false;
        s_confirm_ticks = 0U;
    }

    if (s_confirm_wait_release)
    {
        if (bsp_key_is_down(APP_MENU_KEY_CONFIRM))
        {
            if (!s_confirm_handled)
            {
                s_confirm_ticks++;
                if (s_confirm_ticks >= MENU_LONG_PRESS_TICKS)
                {
                    s_confirm_handled = true;
                    menu_confirm_long();
                }
            }
        }
        else
        {
            if (!s_confirm_handled)
            {
                menu_confirm_short();
            }

            s_confirm_wait_release = false;
            s_confirm_handled = false;
            s_confirm_ticks = 0U;
        }
    }
}

/**
* @brief  状态计时：菜单超时、编辑闪烁、保存结果提示
* @retval 无
*/
static void menu_update_state(void)
{
    if ((s_state == MENU_STATE_SELECT) || (s_state == MENU_STATE_EDIT) ||
        (s_state == MENU_STATE_CAL_EDIT))
    {
        s_state_ticks++;
        if (s_state_ticks >= MENU_IDLE_TIMEOUT_TICKS)
        {
            rt_kprintf("menu: timeout\r\n");
            menu_enter_normal();
            return;
        }
    }

    if ((s_state == MENU_STATE_EDIT) || (s_state == MENU_STATE_CAL_EDIT))
    {
        s_blink_ticks++;
        if (s_blink_ticks >= MENU_BLINK_TICKS)
        {
            s_blink_ticks = 0U;
            s_blink_on = !s_blink_on;
            s_display_dirty = true;
        }
    }
    else if (s_state == MENU_STATE_FEEDBACK)
    {
        if (s_feedback_ticks > 0U)
        {
            s_feedback_ticks--;
            if (s_feedback_ticks == 0U)
            {
                menu_enter_select(false);
            }
        }
    }
    else
    {
        /* NORMAL：无需状态计时 */
    }
}

/**
* @brief  菜单线程入口：10 ms 扫描按键、更新状态、刷新显示
* @param  parameter 未使用
* @retval 无
*/
static void menu_thread_entry(void *parameter)
{
    (void)parameter;

    for (;;)
    {
        bsp_key_scan();
        menu_process_keys();
        menu_update_state();
        menu_refresh_display();
        rt_thread_mdelay(MENU_SCAN_PERIOD_MS);
    }
}

/**
* @brief  初始化并启动参数菜单线程
* @retval RT_EOK 成功；其他值为 rt_thread_init 失败码
*/
rt_err_t app_menu_init(void)
{
    rt_err_t result;

    s_state = MENU_STATE_NORMAL;
    s_index = 0U;
    s_edit_value = 0;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
    s_feedback_ticks = 0U;
    s_blink_on = true;
    s_normal_value = 0;
    s_normal_decimals = 0U;
    s_normal_valid = false;
    s_cal_index = 0U;
    s_cal_repeat_ticks = 0U;
    s_confirm_wait_release = false;
    s_confirm_handled = false;
    s_confirm_ticks = 0U;
    s_up_held = false;
    s_down_held = false;
    s_up_ticks = 0U;
    s_down_ticks = 0U;
    s_display_dirty = true;
    s_shown_alarm = (uint8_t)APP_ALARM_NONE;

    result = rt_thread_init(&s_menu_thread, "menu",
                            menu_thread_entry, RT_NULL,
                            s_menu_stack, sizeof(s_menu_stack),
                            MENU_THREAD_PRIORITY, MENU_THREAD_TIMESLICE);
    if (result == RT_EOK)
    {
        rt_thread_startup(&s_menu_thread);
        rt_kprintf("menu: thread started\r\n");
    }

    return result;
}

/**
* @brief  更新正常显示值
* @param  value    显示值（按 10^decimals 放大）
* @param  decimals 小数位数 0~3
* @param  valid    false 时显示 "----"
* @retval 无
*/
void app_menu_set_normal_value(int32_t value, uint8_t decimals, bool valid)
{
    rt_base_t level;

    if (decimals > 3U)
    {
        decimals = 3U;
    }

    level = rt_hw_interrupt_disable();
    s_normal_value = value;
    s_normal_decimals = decimals;
    s_normal_valid = valid;
    s_display_dirty = true;
    rt_hw_interrupt_enable(level);
}
