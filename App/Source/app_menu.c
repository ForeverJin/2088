/************************************************************************************************/
/**
* @file               app_menu.c
* @author             Digital Pressure Switch Project
* @brief              参数设置菜单实现（两级菜单 + 按键消抖/长按/连发 + 数码管显示）。
*
**************************************************************************************************
* @attention
* 交互状态机（密码页 + 参数设置页）：
*   NORMAL   --短按SET(菜单键)--> SELECT(密码页, P01)
*   SELECT   --UP/DOWN--> 选择 P01…P99（连续编号；未定义的 P19~P97 可选中但不执行动作）
*   SELECT   --短按CONFIRM(确定键)--> EDIT（参数页）/ P8 保存 / P98 零点 / P99 标定
*   SELECT   --短按SET--> NORMAL；长按CONFIRM 或 30s 超时--> NORMAL
*   EDIT     --短按SET--> 选位（选位范围由参数范围决定）
*   EDIT     --UP/DOWN--> 按选中位增减
*   EDIT     --短按CONFIRM--> 写回参数并立即 param_save()，成功后直接回 SELECT；失败提示后回 SELECT
*   EDIT     --长按CONFIRM 或 30s 超时--> NORMAL
*   FEEDBACK --800ms--> SELECT（参数保存/P8/P98/P99 结果）
*
*   参数页选位范围：max≤9 仅个位；max≤99 个位/十位；max≤999 个位/十位/百位；
*   max≤9999 四位。2 位小数参数（P5/P6/P16）按 0.01 存储，对应
*   0.01/0.10/1.00/10.00 四档。
*
*   P99 三点标定（对照参考工程的操作习惯）：
*     SELECT(P99) --短按CONFIRM--> CAL_EDIT
*     每点进入先显示 A/B/C 约 1 秒，随后显示数值；
*     SET     --选位（个分位→十分位→个位→十位循环）
*     UP/DOWN --按选中位增减（0.01/0.10/1.00/10.00 MPa）
*     CONFIRM --采样当前原始值，保存该点并进入下一点
*     第三点 CONFIRM 后统一校验三点，通过才写回参数并保存；失败显示 E-4，原标定不变。
*     结果提示后回 SELECT（密码页）；CAL_EDIT --长按CONFIRM--> NORMAL（取消）；
*     标定页不参与 30s 超时。
*
* 菜单线程是参数 RAM 的唯一写者；测量线程只读参数。
* 参数页确定即 param_save() 写 Flash；P8 保留为“保存全部”的命令项。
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

/* 密码页可选编号范围：P1~P99 连续，UP/DOWN 逐个递增/递减，不再从 P18 直接跳到 P98。
 * 表内未定义的编号（P19~P97）只参与显示和选择，CONFIRM 不执行任何动作。 */
#define MENU_NUMBER_MIN                 (1U)
#define MENU_NUMBER_MAX                 (99U)

/* P99 三点标定：进入每个标定点时先显示 A/B/C 约 1 秒，随后用 4 位数值编辑。
 * SET 选位，UP/DOWN 按位增减，CONFIRM 确认并进入下一点。 */
#define MENU_CAL_BANNER_TICKS           (100U)      /* 1000 ms */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  菜单项元数据
* @note   min/max/decimals 是待产品确认的工程假设（说明书 Q-09 未给出范围/显示位数），
*         后续确认后只改本表。P5/P6 的单位随 P9 变化（0.01 MPa 或 0.01 t），
*         P16 恒为 0.01 MPa，三者统一按 2 位小数显示与编辑。
*/
typedef struct
{
    uint8_t  number;                                /**< P 编号 1~99（仅表内列出的编号有定义） */
    uint16_t offset;                                /**< dps_param_t 字段偏移；动作项为 NONE */
    int32_t  min_value;                             /**< 最小值 */
    int32_t  max_value;                             /**< 最大值，同时决定可选数字位 */
    uint8_t  decimals;                              /**< 显示小数位 */
    uint8_t  flags;                                 /**< MENU_ITEM_FLAG_ACTION */
} menu_item_t;

/**
* @brief  菜单状态
*/
typedef enum
{
    MENU_STATE_NORMAL = 0,                          /**< 正常显示测量值 */
    MENU_STATE_SELECT,                              /**< 密码页：选择参数号 */
    MENU_STATE_EDIT,                                /**< 参数设置页：按位编辑 */
    MENU_STATE_CAL_EDIT,                            /**< 三点标定：A/B/C 逐点编辑，CONFIRM 确认 */
    MENU_STATE_FEEDBACK                             /**< 显示保存结果 */
} menu_state_t;

/*-------------------------------------------variables------------------------------------------*/
#define MENU_ITEM(p, field, min, max, decimals) \
    { (uint8_t)(p), (uint16_t)offsetof(dps_param_t, field), (int32_t)(min), (int32_t)(max), \
      (uint8_t)(decimals), 0U }

#define MENU_ACTION_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_ACTION }

#define MENU_CALIBRATION_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_CALIBRATION }

#define MENU_ZERO_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_ZERO }

/* P1~P18 顺序排列；P8 为保存命令；P98 为零点清零、P99 为三点标定入口（说明书之外的工程约定） */
/* 密码页按编号 P1~P99 连续选择，本表只列有定义的项；其余编号由 menu_current_item() 返回 NULL。 */
static const menu_item_t s_menu_items[] =
{
    MENU_ITEM(1U,  detect1_sensitivity,     0, 9999, 0U),   /* 比例参数；P9=1 时 kg */
    MENU_ITEM(2U,  detect2_sensitivity,     0, 9999, 0U),   /* 比例参数；P9=1 时 kg */
    MENU_ITEM(3U,  detect1_delay_s,         0, 999,  0U),   /* 秒 */
    MENU_ITEM(4U,  detect2_delay_s,         0, 999,  0U),   /* 秒 */
    MENU_ITEM(5U,  overload_upper,          0, 9999, 2U),   /* 0.01 MPa / 0.01 t，0=关闭 */
    MENU_ITEM(6U,  overload_lower,          0, 9999, 2U),   /* 0.01 MPa / 0.01 t，0=关闭 */
    MENU_ITEM(7U,  alarm_auto_recover,      0, 1,    0U),   /* 0=手动 1=自动 */
    MENU_ACTION_ITEM(8U),                                       /* 保存全部参数 */
    MENU_ITEM(9U,  display_mode,            0, 1,    0U),   /* 0=压力 1=重量 */
    MENU_ITEM(10U, cylinder_diameter_mm,    0, 999,  0U),   /* mm */
    MENU_ITEM(11U, cylinder_count,          0, 99,   0U),   /* 支 */
    MENU_ITEM(12U, elevator_accel_ratio,    0, 2000, 0U),   /* 千分比倍率，1000=1.0 */
    MENU_ITEM(13U, platform_weight,         0, 9999, 0U),   /* 平台自重 kg */
    MENU_ITEM(14U, reserved_p14,            0, 9999, 0U),   /* 保留 */
    MENU_ITEM(15U, reserved_p15,            0, 9999, 0U),   /* 保留 */
    MENU_ITEM(16U, limit_pressure,          0, 9999, 2U),   /* 0.01 MPa，0=关闭 */
    MENU_ITEM(17U, filter_time,             0, 999,  0U),   /* ×20 ms */
    MENU_ITEM(18U, relay_polarity,          0, 1,    0U),   /* 0=常闭 1=常开 */
    MENU_ZERO_ITEM(98U),                                        /* 零点清零：采集当前压力存为 DIFF */
    MENU_CALIBRATION_ITEM(99U),                                 /* 三点标定：编辑压力 + 采样 ADC */
};

#define MENU_ITEM_COUNT ((uint8_t)(sizeof(s_menu_items) / sizeof(s_menu_items[0])))

static struct rt_thread s_menu_thread;
static rt_uint8_t       s_menu_stack[MENU_THREAD_STACK_SIZE];

static menu_state_t     s_state = MENU_STATE_NORMAL;
static uint8_t          s_number = MENU_NUMBER_MIN; /* 密码页当前选中的参数号 1~99 */
static int32_t          s_edit_value = 0;
static uint8_t          s_edit_digit = 3U;          /* 当前选中的显示位：0=最高位 3=个位/个分位 */
static uint8_t          s_edit_digit_min = 0U;      /* 允许选中的最高位，由参数范围决定 */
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
 * 中途取消（长按 CONFIRM）丢弃局部缓冲，不破坏已有标定。
 * 标定页无 30 s 超时，只能通过第三点 CONFIRM 完成或长按 CONFIRM 取消退出。 */
static uint8_t          s_cal_index = 0U;
static int32_t          s_cal_pressure[PARAM_CAL_POINTS];
static int32_t          s_cal_raw[PARAM_CAL_POINTS];
static uint8_t          s_cal_digit = 3U;           /* 当前选中的显示位：0=十位 1=个位 2=十分位 3=个分位 */
static uint16_t         s_cal_banner_ticks = 0U;    /* A/B/C 提示剩余节拍 */
static uint16_t         s_cal_notice_ticks = 0U;    /* 标定点采样失败提示剩余节拍 */
static const char       s_cal_labels[PARAM_CAL_POINTS][4] =
{
    { 'A', ' ', ' ', ' ' },
    { 'B', ' ', ' ', ' ' },
    { 'C', ' ', ' ', ' ' },
};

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
static uint8_t menu_edit_positions(const menu_item_t *item);
static void menu_edit_select_digit(void);
static void menu_edit_adjust(int32_t direction);
static void menu_edit_show_value(void);
static void menu_enter_cal(void);
static void menu_cal_cancel(void);
static void menu_cal_select_digit(void);
static void menu_cal_confirm_point(void);
static void menu_cal_adjust(int32_t direction);
static void menu_cal_show_value(void);
static void menu_show_error(int code);
static void menu_select_next(bool log);
static void menu_select_prev(bool log);
static void menu_handle_up_down(int32_t direction, bool log);
static void menu_confirm_short(void);
static void menu_confirm_long(void);
static void menu_do_save(void);
static void menu_do_zero(void);
static void menu_show_select(void);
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
* @brief  按当前选中的参数号查找菜单项
* @retval 找到返回菜单项指针；P19~P97 等未定义编号返回 RT_NULL
* @note   密码页编号范围是 P1~P99，但参数表只列有定义的项，因此用线性查找。
*         表只有 20 项，且在菜单线程里调用，开销可忽略。
*/
static const menu_item_t *menu_current_item(void)
{
    uint8_t i;

    for (i = 0U; i < MENU_ITEM_COUNT; i++)
    {
        if (s_menu_items[i].number == s_number)
        {
            return &s_menu_items[i];
        }
    }

    return RT_NULL;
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
* @brief  进入密码页（参数选择页）
* @param  reset_index true=从 P1 开始（由正常显示进入时）
* @retval 无
*/
static void menu_enter_select(bool reset_index)
{
    if (reset_index)
    {
        s_number = MENU_NUMBER_MIN;
    }

    s_state = MENU_STATE_SELECT;
    s_state_ticks = 0U;
    s_display_dirty = true;
    rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_number);
}

/**
* @brief  按参数范围计算可选数字位数
* @param  item 菜单项
* @retval 1~4：个位、十位、百位、千位
* @note   例如 max=9 只能选个位，max=99 可选个位/十位，max=9999 四位都可选。
*/
static uint8_t menu_edit_positions(const menu_item_t *item)
{
    if (item->max_value <= 9)
    {
        return 1U;
    }
    if (item->max_value <= 99)
    {
        return 2U;
    }
    if (item->max_value <= 999)
    {
        return 3U;
    }

    return 4U;
}

/**
* @brief  进入参数设置页：把当前字段值拷到局部编辑变量，初始化选位
* @retval 无
* @note   字段值超出范围时先夹紧；起始选中个位/个分位，可选最高位由参数范围决定。
*/
static void menu_enter_edit(void)
{
    const menu_item_t *item = menu_current_item();
    int32_t *field;
    uint8_t positions;

    if (item == RT_NULL)
    {
        return;                     /* 未定义编号：不进入编辑 */
    }

    field = menu_field_ptr(item);
    positions = menu_edit_positions(item);

    s_edit_value = *field;
    if (s_edit_value < item->min_value)
    {
        s_edit_value = item->min_value;
    }
    if (s_edit_value > item->max_value)
    {
        s_edit_value = item->max_value;
    }

    s_edit_digit = 3U;
    s_edit_digit_min = (uint8_t)(4U - positions);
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
*         每点进入时先显示 A/B/C 约 1 秒，然后显示数值；起始选中个分位（0.01 MPa）。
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
    s_cal_digit = 3U;
    s_cal_banner_ticks = MENU_CAL_BANNER_TICKS;
    s_cal_notice_ticks = 0U;
    s_state = MENU_STATE_CAL_EDIT;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
    s_blink_on = true;
    s_display_dirty = true;

    rt_kprintf("menu: cal point A, pressure=%d\r\n", (int)s_edit_value);
}

/**
* @brief  取消本次标定，丢弃局部缓冲并回到正常显示
* @retval 无
*/
static void menu_cal_cancel(void)
{
    s_cal_banner_ticks = 0U;
    s_cal_notice_ticks = 0U;
    rt_kprintf("menu: calibration cancelled\r\n");
    menu_enter_normal();
}

/**
* @brief  标定编辑态选位：SET 短按循环选择闪烁位
* @retval 无
* @note   顺序与参考工程一致：个分位(0.01) -> 十分位(0.10) -> 个位(1.00) -> 十位(10.00) -> 回到个分位。
*/
static void menu_cal_select_digit(void)
{
    s_cal_digit = (s_cal_digit == 0U) ? 3U : (uint8_t)(s_cal_digit - 1U);
    s_cal_banner_ticks = 0U;        /* 选位后立即显示数值 */
    s_cal_notice_ticks = 0U;
    s_blink_ticks = 0U;
    s_blink_on = true;
    s_display_dirty = true;
    s_state_ticks = 0U;

    rt_kprintf("menu: cal digit=%u\r\n", (unsigned int)s_cal_digit);
}

/**
* @brief  标定编辑态按方向键：按当前选中的显示位增减
* @param  direction >0=上，<0=下
* @retval 无
* @note   步长表与显示位对应：0=十位(1000)、1=个位(100)、2=十分位(10)、3=个分位(1)。
*         越界不动作（不夹紧），避免按十位编辑时跨位跳变。
*/
static void menu_cal_adjust(int32_t direction)
{
    static const int32_t step_table[4] = { 1000, 100, 10, 1 };
    int32_t step = step_table[s_cal_digit];
    int32_t next = s_edit_value + ((direction > 0) ? step : -step);

    if ((next >= 0) && (next <= SENSOR_PRESSURE_MAX))
    {
        s_edit_value = next;
        s_blink_ticks = 0U;         /* 改动后立即显示新值，避免停在消隐相位 */
        s_blink_on = true;
        s_display_dirty = true;
    }

    s_cal_banner_ticks = 0U;        /* 按键后立即显示数值 */
    s_cal_notice_ticks = 0U;
    s_state_ticks = 0U;
}

/**
* @brief  标定编辑态 CONFIRM：采样当前 ADC 作为该点原始值，并进入下一点
* @retval 无
* @note   采样不访问总线，只取测量线程维护的最近原始值，避免与测量线程争用 SCK/DOUT。
*         采样失败停留在当前点并短暂提示 E-3；三点不自洽（压力非递增/原始值非单调）
*         显示 E-4 且不写 RAM/Flash；第三点通过后统一写回并保存。
*/
static void menu_cal_confirm_point(void)
{
    dps_param_t *param;
    param_status_t status;
    int32_t raw;
    rt_base_t level;
    uint8_t i;

    s_state_ticks = 0U;
    s_cal_banner_ticks = 0U;

    if (sensor_get_last_raw(&raw) != SENSOR_OK)
    {
        rt_kprintf("menu: cal point %c sample failed\r\n", (char)('A' + s_cal_index));
        s_cal_notice_ticks = MENU_FEEDBACK_TICKS;
        s_display_dirty = true;
        return;
    }

    s_cal_pressure[s_cal_index] = s_edit_value;
    s_cal_raw[s_cal_index] = raw;

    rt_kprintf("menu: cal point %c raw=%d pressure=%d\r\n",
               (char)('A' + s_cal_index), (int)raw, (int)s_edit_value);

    if (s_cal_index < (uint8_t)(PARAM_CAL_POINTS - 1U))
    {
        /* 进入下一点：沿用该点原有标定压力，显示 A/B/C 提示后进入编辑 */
        s_cal_index++;
        s_edit_value = s_cal_pressure[s_cal_index];
        s_cal_digit = 3U;
        s_cal_banner_ticks = MENU_CAL_BANNER_TICKS;
        s_cal_notice_ticks = 0U;
        s_blink_ticks = 0U;
        s_blink_on = true;
        s_state_ticks = 0U;
        s_display_dirty = true;

        rt_kprintf("menu: cal point %c, pressure=%d\r\n",
                   (char)('A' + s_cal_index), (int)s_edit_value);
        return;
    }

    if (!sensor_calibration_valid_arrays(s_cal_raw, s_cal_pressure))
    {
        rt_kprintf("menu: calibration invalid (raw monotonic / pressure increasing)\r\n");
        menu_show_error(4);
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

    status = param_save();
    if (status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_enter_select(false);
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)status);
        menu_show_error((int)status);
    }
}

/**
* @brief  显示标定页当前内容：采样失败提示 / A/B/C 提示 / 数值与选中位闪烁
* @retval 无
*/
static void menu_cal_show_value(void)
{
    const char notice[4] = { 'E', '-', '3', ' ' };

    if (s_cal_notice_ticks > 0U)
    {
        bsp_seg_show_text(notice, 0U);
        return;
    }

    if (s_cal_banner_ticks > 0U)
    {
        bsp_seg_show_text(s_cal_labels[s_cal_index % PARAM_CAL_POINTS], 0U);
        return;
    }

    /* 选中位闪烁；空白高位在开相显示横线，保证能看到当前选中的位置 */
    bsp_seg_show_number_fixed_edit(s_edit_value, SENSOR_PRESSURE_DECIMALS, s_cal_digit, s_blink_on);
}

/**
* @brief  选择下一个参数（循环）
* @param  log true=打印 RTT 日志（连发时不打印）
* @retval 无
*/
static void menu_select_next(bool log)
{
    s_number = (s_number >= MENU_NUMBER_MAX) ? MENU_NUMBER_MIN : (uint8_t)(s_number + 1U);
    s_state_ticks = 0U;
    s_display_dirty = true;

    if (log)
    {
        rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_number);
    }
}

/**
* @brief  选择上一个参数（循环）
* @param  log true=打印 RTT 日志（连发时不打印）
* @retval 无
*/
static void menu_select_prev(bool log)
{
    s_number = (s_number <= MENU_NUMBER_MIN) ? MENU_NUMBER_MAX : (uint8_t)(s_number - 1U);
    s_state_ticks = 0U;
    s_display_dirty = true;

    if (log)
    {
        rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_number);
    }
}

/**
* @brief  参数页选位：SET 短按循环选择闪烁位
* @retval 无
* @note   只在参数范围允许的位数内循环，例如范围 0~9 只能停在个位。
*/
static void menu_edit_select_digit(void)
{
    if (s_edit_digit > s_edit_digit_min)
    {
        s_edit_digit--;
    }
    else
    {
        s_edit_digit = 3U;
    }

    s_blink_ticks = 0U;
    s_blink_on = true;
    s_display_dirty = true;
    s_state_ticks = 0U;
}

/**
* @brief  参数页按选中位增减
* @param  direction >0=上，<0=下
* @retval 无
* @note   步长表与显示位对应：0=千位(1000)、1=百位(100)、2=十位(10)、3=个位(1)；
*         结果超出 [min,max] 时不动作，避免按高位编辑时跨位跳变。
*/
static void menu_edit_adjust(int32_t direction)
{
    static const int32_t step_table[4] = { 1000, 100, 10, 1 };
    const menu_item_t *item = menu_current_item();
    int32_t step = step_table[s_edit_digit];
    int32_t next = s_edit_value + ((direction > 0) ? step : -step);

    if (item == RT_NULL)
    {
        return;
    }

    if ((next >= item->min_value) && (next <= item->max_value))
    {
        s_edit_value = next;
        s_blink_ticks = 0U;         /* 改动后立即显示新值，避免停在消隐相位 */
        s_blink_on = true;
        s_display_dirty = true;
    }

    s_state_ticks = 0U;
}

/**
* @brief  显示参数页当前值，选中位闪烁
* @retval 无
*/
static void menu_edit_show_value(void)
{
    const menu_item_t *item = menu_current_item();

    if (item != RT_NULL)
    {
        bsp_seg_show_number_fixed_edit(s_edit_value, item->decimals, s_edit_digit, s_blink_on);
    }
}

/**
* @brief  处理 UP/DOWN 的方向动作
* @param  direction >0=上，<0=下
* @param  log       true=打印选择日志
* @retval 无
* @note   参数页和 P99 标定页都按当前选中的显示位增减，连发由 menu_process_keys 的按住计时负责。
*/
static void menu_handle_up_down(int32_t direction, bool log)
{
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
        /* 按当前选中的显示位增减 */
        menu_edit_adjust(direction);
    }
    else if (s_state == MENU_STATE_CAL_EDIT)
    {
        /* 按当前选中的显示位增减；连发由 menu_process_keys 的按住计时负责 */
        menu_cal_adjust(direction);
    }
    else
    {
        /* NORMAL/FEEDBACK：忽略 */
    }
}

/**
* @brief  CONFIRM 短按：密码页进入参数页/动作项，参数页立即保存并回密码页，
*         P99 标定页确认当前点并进入下一点
* @retval 无
*/
static void menu_confirm_short(void)
{
    const menu_item_t *item;
    int32_t *field;
    param_status_t status;

    s_state_ticks = 0U;

    if (s_state == MENU_STATE_SELECT)
    {
        item = menu_current_item();

        if (item == RT_NULL)
        {
            /* P19~P97 等未定义编号：可以选中查看，但不执行任何动作 */
            rt_kprintf("menu: P%02u undefined\r\n", (unsigned int)s_number);
        }
        else if ((item->flags & MENU_ITEM_FLAG_ZERO) != 0U)
        {
            menu_do_zero();
        }
        else if ((item->flags & MENU_ITEM_FLAG_CALIBRATION) != 0U)
        {
            menu_enter_cal();
        }
        else if ((item->flags & MENU_ITEM_FLAG_ACTION) != 0U)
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
        item = menu_current_item();
        if (item == RT_NULL)
        {
            menu_enter_normal();
            return;
        }

        field = menu_field_ptr(item);
        *field = s_edit_value;
        rt_kprintf("menu: set P%02u = %d\r\n",
                   (unsigned int)item->number, (int)s_edit_value);

        /* 参数页按确定立即落盘，成功后回密码页 */
        status = param_save();
        if (status == PARAM_OK)
        {
            rt_kprintf("menu: param save ok\r\n");
            menu_enter_select(false);
        }
        else
        {
            rt_kprintf("menu: param save failed %d\r\n", (int)status);
            menu_show_error((int)status);
        }
    }
    else if (s_state == MENU_STATE_CAL_EDIT)
    {
        /* 标定页 CONFIRM 确认当前点并进入下一点 */
        menu_cal_confirm_point();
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
* @brief  CONFIRM 长按：放弃编辑 / 取消标定并返回正常显示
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
        menu_cal_cancel();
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
* @brief  显示保存/操作失败代码并进入提示态；提示结束后回密码页
* @param  code 失败码（取绝对值，显示 "E-n"，n>9 时按 9 显示）
* @retval 无
* @note   保存成功不再显示 "1"，直接回密码页；只有失败才进入本提示态。
*/
static void menu_show_error(int code)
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

    s_state = MENU_STATE_FEEDBACK;
    s_feedback_ticks = MENU_FEEDBACK_TICKS;
    s_state_ticks = 0U;
    s_display_dirty = true;
}

/**
* @brief  执行保存（P8）并进入结果提示态
* @retval 无
*/
static void menu_do_save(void)
{
    param_status_t status = param_save();

    if (status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_enter_select(false);
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)status);
        menu_show_error((int)status);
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
        menu_show_error(4);
        return;
    }

    if (sensor_get_last_raw(&raw) != SENSOR_OK)
    {
        rt_kprintf("menu: zero failed, no sample\r\n");
        menu_show_error(3);
        return;
    }

    /* 未减旧零点的当前压力（参考工程 DIFF = CalPressur(AD)） */
    pressure = sensor_raw_to_pressure(raw, param, RT_NULL, RT_NULL);
    param->zero_offset = pressure;
    rt_kprintf("menu: zero offset=%d\r\n", (int)pressure);

    status = param_save();
    if (status == PARAM_OK)
    {
        menu_enter_select(false);
    }
    else
    {
        rt_kprintf("menu: zero save failed %d\r\n", (int)status);
        menu_show_error((int)status);
    }
}

/**
* @brief  显示密码页参数号（P01~P99）
* @retval 无
*/
static void menu_show_select(void)
{
    char text[4];
    uint8_t number = s_number;

    text[0] = 'P';
    text[1] = (char)('0' + (number / 10U));
    text[2] = (char)('0' + (number % 10U));
    text[3] = ' ';

    bsp_seg_show_text(text, 0U);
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
            menu_edit_show_value();
            break;

        case MENU_STATE_CAL_EDIT:
            menu_cal_show_value();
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
            /* 参数页 SET 作为“移位”键，循环选择闪烁位 */
            menu_edit_select_digit();
        }
        else if (s_state == MENU_STATE_CAL_EDIT)
        {
            /* 标定页 SET 作为“移位”键，循环选择闪烁位 */
            menu_cal_select_digit();
        }
        else
        {
            /* 密码页 SET 返回主页面 */
            menu_enter_normal();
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
* @brief  状态计时：菜单超时、标定点提示、编辑闪烁、保存结果提示
* @retval 无
*/
static void menu_update_state(void)
{
    if ((s_state == MENU_STATE_SELECT) || (s_state == MENU_STATE_EDIT))
    {
        s_state_ticks++;
        if (s_state_ticks >= MENU_IDLE_TIMEOUT_TICKS)
        {
            rt_kprintf("menu: timeout\r\n");
            menu_enter_normal();
            return;
        }
    }

    if (s_state == MENU_STATE_CAL_EDIT)
    {
        /* 标定页不参与 30 s 超时；A/B/C 提示和采样失败提示各自倒计时 */
        if (s_cal_banner_ticks > 0U)
        {
            s_cal_banner_ticks--;
            if (s_cal_banner_ticks == 0U)
            {
                s_display_dirty = true;
            }
        }

        if (s_cal_notice_ticks > 0U)
        {
            s_cal_notice_ticks--;
            if (s_cal_notice_ticks == 0U)
            {
                s_display_dirty = true;
            }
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
                /* 所有参数/动作/标定结果提示结束后都回密码页 */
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
    s_number = MENU_NUMBER_MIN;
    s_edit_value = 0;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
    s_feedback_ticks = 0U;
    s_blink_on = true;
    s_normal_value = 0;
    s_normal_decimals = 0U;
    s_normal_valid = false;
    s_cal_index = 0U;
    s_cal_digit = 3U;
    s_cal_banner_ticks = 0U;
    s_cal_notice_ticks = 0U;
    s_edit_digit = 3U;
    s_edit_digit_min = 0U;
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
