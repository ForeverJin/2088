/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <rthw.h>
#include <stddef.h>
#include <string.h>
#include "app_menu.h"
#include "param.h"
#include "sensor.h"
#include "app_measure.h"
#include "app_cal.h"
#include "app_log.h"
#include "app_menu_view.h"
#include "display.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 时间单位为 10 ms 扫描节拍 */
#define MENU_LONG_TICKS                 (100U)      /* 菜单内长按 1 s：取消/返回 */
#define MENU_NORMAL_LONG_TICKS          (500U)      /* 测量态长按 5 s：PV 清零 */
#define MENU_REPEAT_DELAY_TICKS         (50U)       /* 按住 500 ms 后连发 */
#define MENU_REPEAT_PERIOD_TICKS        (10U)       /* 连发间隔 100 ms */
#define MENU_REPEAT_STEP1_TICKS         (200U)      /* 按住 2 s 后步进 10 */
#define MENU_REPEAT_STEP2_TICKS         (400U)      /* 4 s 后步进 100 */
#define MENU_REPEAT_STEP3_TICKS         (600U)      /* 6 s 后步进 1000 */
#define MENU_TIMEOUT_MENU_TICKS         (6000U)     /* 菜单态 60 s 无操作退出 */
#define MENU_TIMEOUT_SHORT_TICKS        (3000U)     /* PIN / PV 清零 30 s */
#define MENU_FEEDBACK_TICKS             (80U)       /* 提示 800 ms */

#define MENU_BLINK_TICKS                (50U)       /* 500 ms 闪烁半周期 */
#define MENU_CALOT_ALT_TICKS            (100U)      /* 校正点压力/A-D 1 s 交替 */

#define MENU_OFFSET_TRANSIENT           (0xFFFFU)   /* 菜单临时项（rSt），不映射到参数字段 */
#define MENU_POINT_LAST                 (0xFEU)     /* AdH：最后一个校正点 */
#define MENU_POINT_NONE                 (0xFFU)
#define MENU_ITEM_MAX                   (32U)

#define APP_MENU_FIT_POINTS_MIN         (3U)
#define APP_MENU_FIT_POINTS_MAX         (8U)
#define APP_MENU_FIT_POINTS_DEFAULT     (5U)
#define MENU_FIT_SAMPLE_TIMEOUT_MS      (3000U)
#define APP_MENU_TCAL_N_MIN             (2U)
#define APP_MENU_TCAL_N_MAX             (APP_CAL_N_MAX)
#define APP_MENU_TCAL_N_DEFAULT         (3U)

/*-----------------------------------------type define------------------------------------------*/
typedef enum
{
    MENU_LEVEL_NORMAL = 0,
    MENU_LEVEL_ADVANCED,
    MENU_LEVEL_PRODUCTION
} menu_level_t;

typedef enum
{
    MENU_KIND_VALUE = 0,                /* 数值编辑 */
    MENU_KIND_ENUM,                     /* 枚举选择 */
    MENU_KIND_END,                      /* End 保存/退出 */
    MENU_KIND_CAL_PT,                   /* AdL/Ad1~Ad3/AdH */
    MENU_KIND_FIT,                      /* P97 多点拟合 */
    MENU_KIND_TCAL                      /* P96 温度补偿 */
} menu_item_kind_t;

typedef enum
{
    MENU_ENUM_BAUD = 0,
    MENU_ENUM_PARITY,
    MENU_ENUM_UNIT,
    MENU_ENUM_SHO,
    MENU_ENUM_FIL,
    MENU_ENUM_YESNO,
    MENU_ENUM_ENDIAN,
    MENU_ENUM_LIN,
    MENU_ENUM_RESTORE,
    MENU_ENUM_END
} menu_enum_id_t;

typedef struct
{
    uint8_t     level;                  /* menu_level_t */
    const char *prompt;                 /* 3 字符提示 */
    uint8_t     kind;                   /* menu_item_kind_t */
    uint16_t    offset;                 /* dps_param_t 字段偏移；临时项为 MENU_OFFSET_TRANSIENT */
    uint8_t     point_index;            /* CAL_PT：点下标；MENU_POINT_LAST=最后一点 */
    int32_t     min_value;
    int32_t     max_value;
    uint8_t     decimals;               /* 0xFF = 用当前单位的小数位 */
    uint8_t     unit_src;               /* 0=无 1=用户单位 2=工厂单位 */
    uint8_t     enum_id;                /* menu_enum_id_t */
} menu_item_def_t;

typedef enum
{
    MENU_STATE_NORMAL = 0,
    MENU_STATE_PIN,
    MENU_STATE_BROWSE,
    MENU_STATE_EDIT,
    MENU_STATE_CHOICE,
    MENU_STATE_CAL_POINT,
    MENU_STATE_FIT_EDIT,
    MENU_STATE_TCAL_EDIT,
    MENU_STATE_FEEDBACK
} menu_state_t;

typedef enum
{
    MENU_CHOICE_END = 0,
    MENU_CHOICE_PVZERO
} menu_choice_kind_t;

typedef enum
{
    MENU_FIT_COUNT = 0,
    MENU_FIT_POINT
} menu_fit_phase_t;

typedef enum
{
    MENU_TCAL_COUNT_M = 0,
    MENU_TCAL_COUNT_N,
    MENU_TCAL_TEMP,
    MENU_TCAL_TEMP_WAIT,
    MENU_TCAL_POINT,
    MENU_TCAL_POINT_WAIT
} menu_tcal_phase_t;

/*-------------------------------------------variables------------------------------------------*/
#define ITEM_VALUE(level, prompt, field, minv, maxv, dec) \
    { (uint8_t)(level), (prompt), MENU_KIND_VALUE, (uint16_t)offsetof(dps_param_t, field), MENU_POINT_NONE, \
      (int32_t)(minv), (int32_t)(maxv), (uint8_t)(dec), 0U, 0U }

#define ITEM_ENUM(level, prompt, field, eid) \
    { (uint8_t)(level), (prompt), MENU_KIND_ENUM, (uint16_t)offsetof(dps_param_t, field), MENU_POINT_NONE, \
      0, 0, 0U, 0U, (uint8_t)(eid) }

#define ITEM_PRESS(level, prompt, field, usrc) \
    { (uint8_t)(level), (prompt), MENU_KIND_VALUE, (uint16_t)offsetof(dps_param_t, field), MENU_POINT_NONE, \
      -19999, 99999, 0xFFU, (uint8_t)(usrc), 0U }

#define ITEM_CAL(level, prompt, idx) \
    { (uint8_t)(level), (prompt), MENU_KIND_CAL_PT, 0U, (uint8_t)(idx), 0, 0, 0U, 0U, 0U }

#define ITEM_ACTION(level, prompt, kind) \
    { (uint8_t)(level), (prompt), (uint8_t)(kind), 0U, MENU_POINT_NONE, 0, 0, 0U, 0U, 0U }

static const menu_item_def_t s_normal_items[] =
{
    ITEM_VALUE(MENU_LEVEL_NORMAL, "Adr", slave_addr, 1, 247, 0U),
    ITEM_ENUM(MENU_LEVEL_NORMAL, "bot", baud_code, MENU_ENUM_BAUD),
    ITEM_ENUM(MENU_LEVEL_NORMAL, "Pty", parity, MENU_ENUM_PARITY),
    ITEM_ENUM(MENU_LEVEL_NORMAL, "Unt", user_unit, MENU_ENUM_UNIT),
    ITEM_VALUE(MENU_LEVEL_NORMAL, "dot", user_dot, 0, PARAM_DECIMAL_MAX, 0U),
    ITEM_ENUM(MENU_LEVEL_NORMAL, "SHO", display_sho, MENU_ENUM_SHO),
    ITEM_ACTION(MENU_LEVEL_NORMAL, "End", MENU_KIND_END),
};

static const menu_item_def_t s_advanced_items[] =
{
    ITEM_ENUM(MENU_LEVEL_ADVANCED, "dAL", alarm_enable, MENU_ENUM_YESNO),
    ITEM_PRESS(MENU_LEVEL_ADVANCED, "oFS", offset, 1U),
    ITEM_VALUE(MENU_LEVEL_ADVANCED, "COE", coeff_x10000, PARAM_COEFF_X10000_MIN, PARAM_COEFF_X10000_MAX, 4U),
    ITEM_ENUM(MENU_LEVEL_ADVANCED, "FIL", filter_level, MENU_ENUM_FIL),
    ITEM_ENUM(MENU_LEVEL_ADVANCED, "LAg", endianness, MENU_ENUM_ENDIAN),
    { (uint8_t)MENU_LEVEL_ADVANCED, "rSt", MENU_KIND_ENUM, MENU_OFFSET_TRANSIENT, MENU_POINT_NONE,
      0, 0, 0U, 0U, (uint8_t)MENU_ENUM_RESTORE },
    ITEM_ACTION(MENU_LEVEL_ADVANCED, "End", MENU_KIND_END),
};

static const menu_item_def_t s_production_items[] =
{
    ITEM_VALUE(MENU_LEVEL_PRODUCTION, "dAt", prod_id, 0, 99999, 0U),
    ITEM_ENUM(MENU_LEVEL_PRODUCTION, "Unt", factory_unit, MENU_ENUM_UNIT),
    ITEM_VALUE(MENU_LEVEL_PRODUCTION, "dot", factory_dot, 0, PARAM_DECIMAL_MAX, 0U),
    ITEM_PRESS(MENU_LEVEL_PRODUCTION, "dPL", range_low, 2U),
    ITEM_PRESS(MENU_LEVEL_PRODUCTION, "dPH", range_high, 2U),
    ITEM_VALUE(MENU_LEVEL_PRODUCTION, "PGA", pga, 1, 128, 0U),
    ITEM_ENUM(MENU_LEVEL_PRODUCTION, "LIn", cal_point_count, MENU_ENUM_LIN),
    ITEM_CAL(MENU_LEVEL_PRODUCTION, "AdL", 0U),
    ITEM_CAL(MENU_LEVEL_PRODUCTION, "Ad1", 1U),
    ITEM_CAL(MENU_LEVEL_PRODUCTION, "Ad2", 2U),
    ITEM_CAL(MENU_LEVEL_PRODUCTION, "Ad3", 3U),
    ITEM_CAL(MENU_LEVEL_PRODUCTION, "AdH", MENU_POINT_LAST),
    ITEM_PRESS(MENU_LEVEL_PRODUCTION, "bSL", range_out_low, 2U),
    ITEM_PRESS(MENU_LEVEL_PRODUCTION, "bSH", range_out_high, 2U),
    ITEM_VALUE(MENU_LEVEL_PRODUCTION, "ZrO", zero_suppress, 0, PARAM_ZERO_SUPPRESS_MAX, 2U),
    ITEM_ENUM(MENU_LEVEL_PRODUCTION, "dAL", alarm_enable, MENU_ENUM_YESNO),
    ITEM_ACTION(MENU_LEVEL_PRODUCTION, "P96", MENU_KIND_TCAL),
    ITEM_ACTION(MENU_LEVEL_PRODUCTION, "P97", MENU_KIND_FIT),
    ITEM_ACTION(MENU_LEVEL_PRODUCTION, "End", MENU_KIND_END),
};

static const char *const s_baud_text[PARAM_BAUD_COUNT] =
{
    "1200", "2400", "4800", "9600", "19200", "38400", "57600", "115.2"
};

static const char *const s_parity_text[] = { "NONE", "EVEN", "ODD" };
static const char *const s_unit_text[PARAM_UNIT_COUNT] =
{
    "MPA", "KPA", "PA", "BAR", "MBAR", "PSI", "MH2O", "MMH2O", "KG/CM", "M", "MM"
};
static const char *const s_sho_text[] = { "PV", "PCT", "AUT" };
static const char *const s_fil_text[] = { "LOW", "MID", "HIGH" };
static const char *const s_yesno_text[] = { "NO", "YES" };
static const char *const s_endian_text[] = { "BIG", "LIT" };
static const int32_t s_lin_values[] = { 2, 3, 5 };
static const char *const s_lin_text[] = { "2", "3", "5" };
static const char *const s_restore_text[] = { "NO", "YES" };
static const char *const s_end_text[] = { "NSAVE", "SAVE" };
static const char *const s_pvzero_text[] = { "NO", "YES", "RESET" };

static const int32_t s_pow10[5] = { 1, 10, 100, 1000, 10000 };

static menu_state_t     s_state = MENU_STATE_NORMAL;
static uint16_t         s_state_ticks = 0U;
static uint16_t         s_blink_ticks = 0U;
static bool             s_blink_hide = false;

static const menu_item_def_t *s_visible[MENU_ITEM_MAX];
static uint8_t          s_visible_count = 0U;
static uint8_t          s_item_index = 0U;

static dps_param_t      s_work;                     /* 菜单工作副本 */
static bool             s_work_active = false;
static uint32_t         s_work_seq = 0U;            /* 进入菜单时的参数序号，End=SAVE 冲突检测 */
static bool             s_restore_factory = false;  /* rSt 临时项 */

static int32_t          s_edit_value = 0;
static uint8_t          s_edit_decimals = 0U;
static uint8_t          s_edit_cursor = 0U;         /* 从右起的位（0=个位） */
static uint8_t          s_edit_enum_index = 0U;
static bool             s_edit_signed = false;
static display_unit_t   s_edit_unit = DISPLAY_UNIT_NONE;

static int32_t          s_pin_value = 0;
static uint8_t          s_pin_cursor = 0U;          /* 从左起 0~4 */

static menu_choice_kind_t s_choice_kind = MENU_CHOICE_END;
static uint8_t            s_choice_index = 0U;

/* 校正点 */
static uint8_t          s_cal_index = 0U;
static uint8_t          s_cal_phase = 0U;           /* 0=显示压力 1=采集中 2=已稳定待确认 */
static int32_t          s_cal_raw = 0;
static int32_t          s_cal_raws[PARAM_CAL_POINTS_MAX];
static int32_t          s_cal_p_kpa[PARAM_CAL_POINTS_MAX];
static int32_t          s_cal_edit_value = 0;       /* 工厂单位显示值 */

/* 提示态 */
static bool             s_feedback_ok = false;
static int8_t           s_feedback_code = 0;
static const char      *s_feedback_detail = RT_NULL;
static uint16_t         s_feedback_ticks = 0U;
static menu_state_t     s_feedback_return = MENU_STATE_NORMAL;

/* P97/P96 状态 */
#if DPS_USING_SENSOR_FIT
static menu_fit_phase_t s_fit_phase = MENU_FIT_COUNT;
static uint8_t          s_fit_count = APP_MENU_FIT_POINTS_DEFAULT;
static uint8_t          s_fit_index = 0U;
static int16_t          s_fit_p[APP_MENU_FIT_POINTS_MAX];
static int32_t          s_fit_p_kpa[APP_MENU_FIT_POINTS_MAX];
static int32_t          s_fit_raw[APP_MENU_FIT_POINTS_MAX];
static menu_tcal_phase_t s_tcal_phase = MENU_TCAL_COUNT_M;
static uint8_t          s_tcal_m = APP_MENU_FIT_POINTS_DEFAULT;
static uint8_t          s_tcal_n = APP_MENU_TCAL_N_DEFAULT;
static uint8_t          s_tcal_ti = 0U;
static uint8_t          s_tcal_pi = 0U;
#endif

/* 按键状态 */
static bool     s_set_held = false;
static bool     s_set_long_done = false;
static uint16_t s_set_ticks = 0U;
static bool     s_up_held = false;
static uint16_t s_up_ticks = 0U;
static bool     s_down_held = false;
static uint16_t s_down_ticks = 0U;
static bool     s_down_moved = false;                   /* 按下时已先移位（PIN/无符号数值），长按时回退 */

static bool      s_service_started = false;
static rt_tick_t s_view_last_tick = 0U;
static bool      s_view_dirty = false;                  /* 按键动作后立即刷新显示，不等周期 */

/*-------------------------------------------functions------------------------------------------*/
static void menu_enter_normal(void);
static void menu_enter_level(menu_level_t level);
static void menu_enter_edit(void);
static void menu_enter_choice(menu_choice_kind_t kind);
static void menu_update_state(void);
static void menu_process_keys(void);
static void menu_view_refresh(void);
static void menu_view_tick(void);
static void menu_view_build(app_menu_view_info_t *info);
static void menu_tcal_poll(void);
static bool menu_cal_show_raw(void);
static bool menu_cal_point_order_ok(void);
#if DPS_USING_SENSOR_FIT
static void menu_fit_confirm(void);
static void menu_fit_cancel(void);
static void menu_fit_adjust(int32_t direction, int32_t step);
static void menu_tcal_confirm(void);
static void menu_tcal_cancel(void);
static void menu_tcal_adjust(int32_t direction, int32_t step);
#endif

/*------------------------------------------菜单表工具------------------------------------------*/
static uint8_t menu_enum_count(uint8_t eid)
{
    switch (eid)
    {
    case MENU_ENUM_BAUD:    return PARAM_BAUD_COUNT;
    case MENU_ENUM_PARITY:  return 3U;
    case MENU_ENUM_UNIT:    return PARAM_UNIT_COUNT;
    case MENU_ENUM_SHO:     return 3U;
    case MENU_ENUM_FIL:     return 3U;
    case MENU_ENUM_YESNO:   return 2U;
    case MENU_ENUM_ENDIAN:  return 2U;
    case MENU_ENUM_LIN:     return 3U;
    case MENU_ENUM_RESTORE: return 2U;
    case MENU_ENUM_END:     return 2U;
    default:                return 0U;
    }
}

static int32_t menu_enum_value(uint8_t eid, uint8_t index)
{
    if (eid == MENU_ENUM_LIN)
    {
        if (index >= 3U)
        {
            index = 2U;
        }
        return s_lin_values[index];
    }

    return (int32_t)index;
}

static uint8_t menu_enum_index_of(uint8_t eid, int32_t value)
{
    uint8_t i;

    if (eid == MENU_ENUM_LIN)
    {
        for (i = 0U; i < 3U; i++)
        {
            if (s_lin_values[i] == value)
            {
                return i;
            }
        }
        return 1U;
    }

    if ((value < 0) || (value >= (int32_t)menu_enum_count(eid)))
    {
        return 0U;
    }

    return (uint8_t)value;
}

static const char *menu_enum_text(uint8_t eid, uint8_t index)
{
    switch (eid)
    {
    case MENU_ENUM_BAUD:    return (index < PARAM_BAUD_COUNT) ? s_baud_text[index] : s_baud_text[0];
    case MENU_ENUM_PARITY:  return (index < 3U) ? s_parity_text[index] : s_parity_text[0];
    case MENU_ENUM_UNIT:    return (index < PARAM_UNIT_COUNT) ? s_unit_text[index] : s_unit_text[0];
    case MENU_ENUM_SHO:     return (index < 3U) ? s_sho_text[index] : s_sho_text[0];
    case MENU_ENUM_FIL:     return (index < 3U) ? s_fil_text[index] : s_fil_text[0];
    case MENU_ENUM_YESNO:   return (index < 2U) ? s_yesno_text[index] : s_yesno_text[0];
    case MENU_ENUM_ENDIAN:  return (index < 2U) ? s_endian_text[index] : s_endian_text[0];
    case MENU_ENUM_LIN:     return (index < 3U) ? s_lin_text[index] : s_lin_text[0];
    case MENU_ENUM_RESTORE: return (index < 2U) ? s_restore_text[index] : s_restore_text[0];
    case MENU_ENUM_END:     return (index < 2U) ? s_end_text[index] : s_end_text[0];
    default:                return "";
    }
}

static const menu_item_def_t *menu_level_array(menu_level_t level, uint8_t *count)
{
    switch (level)
    {
    case MENU_LEVEL_NORMAL:
        *count = (uint8_t)(sizeof(s_normal_items) / sizeof(s_normal_items[0]));
        return s_normal_items;
    case MENU_LEVEL_ADVANCED:
        *count = (uint8_t)(sizeof(s_advanced_items) / sizeof(s_advanced_items[0]));
        return s_advanced_items;
    case MENU_LEVEL_PRODUCTION:
    default:
        *count = (uint8_t)(sizeof(s_production_items) / sizeof(s_production_items[0]));
        return s_production_items;
    }
}

static bool menu_item_visible(const menu_item_def_t *item)
{
    if (item->kind == MENU_KIND_CAL_PT)
    {
        int32_t n = s_work.cal_point_count;

        if (item->point_index == 1U)
        {
            return (n >= 3);
        }
        if ((item->point_index == 2U) || (item->point_index == 3U))
        {
            return (n == 5);
        }
    }

    return true;
}

static void menu_build_visible(menu_level_t level)
{
    const menu_item_def_t *items;
    uint8_t count;
    uint8_t i;

    items = menu_level_array(level, &count);
    s_visible_count = 0U;

    for (i = 0U; (i < count) && (s_visible_count < MENU_ITEM_MAX); i++)
    {
        if (menu_item_visible(&items[i]))
        {
            s_visible[s_visible_count] = &items[i];
            s_visible_count++;
        }
    }

    if (s_item_index >= s_visible_count)
    {
        s_item_index = 0U;
    }
}

static const menu_item_def_t *menu_current_item(void)
{
    if ((s_item_index >= s_visible_count) || (s_visible_count == 0U))
    {
        return RT_NULL;
    }

    return s_visible[s_item_index];
}

static int32_t *menu_item_field(const menu_item_def_t *item)
{
    if (item == RT_NULL)
    {
        return RT_NULL;
    }

    if (item->kind == MENU_KIND_CAL_PT)
    {
        uint8_t idx = item->point_index;

        if (idx == MENU_POINT_LAST)
        {
            int32_t n = s_work.cal_point_count;
            if ((n < PARAM_CAL_POINTS_MIN) || (n > PARAM_CAL_POINTS_MAX))
            {
                n = PARAM_CAL_POINTS_MIN;
            }
            idx = (uint8_t)(n - 1);
        }

        if (idx < PARAM_CAL_POINTS_MAX)
        {
            return &s_work.cal_point_pressure[idx];
        }
        return RT_NULL;
    }

    if (item->offset == MENU_OFFSET_TRANSIENT)
    {
        return RT_NULL;
    }

    return (int32_t *)((uint8_t *)&s_work + item->offset);
}

/**
* @brief  取当前单位/小数位
*/
static void menu_current_unit(uint8_t unit_src, int32_t *unit_code, int32_t *dot)
{
    if (unit_src == 1U)
    {
        *unit_code = s_work.user_unit;
        *dot = s_work.user_dot;
    }
    else
    {
        *unit_code = s_work.factory_unit;
        *dot = s_work.factory_dot;
    }
}

/**
* @brief  菜单压力项/小数位项对应的当前单位代码
*/
static int32_t menu_item_unit_code(const menu_item_def_t *item)
{
    if (item->kind == MENU_KIND_CAL_PT)
    {
        return s_work.factory_unit;
    }
    if (item->unit_src == 1U)
    {
        return s_work.user_unit;
    }
    if (item->unit_src == 2U)
    {
        return s_work.factory_unit;
    }
    if (item->offset == (uint16_t)offsetof(dps_param_t, user_dot))
    {
        return s_work.user_unit;
    }
    if (item->offset == (uint16_t)offsetof(dps_param_t, factory_dot))
    {
        return s_work.factory_unit;
    }
    return s_work.factory_unit;
}

/**
* @brief  菜单项在浏览/编辑页的提示符（按需求显示当前压力单位/ID/%）
*/
static const char *menu_item_prompt(const menu_item_def_t *item)
{
    if ((item->kind == MENU_KIND_VALUE) || (item->kind == MENU_KIND_CAL_PT))
    {
        if (item->offset == (uint16_t)offsetof(dps_param_t, zero_suppress))
        {
            return "%";
        }
        if (item->offset == (uint16_t)offsetof(dps_param_t, prod_id))
        {
            return "ID";
        }
        if ((item->unit_src != 0U) ||
            (item->offset == (uint16_t)offsetof(dps_param_t, user_dot)) ||
            (item->offset == (uint16_t)offsetof(dps_param_t, factory_dot)))
        {
            return app_menu_view_unit_prompt(menu_item_unit_code(item));
        }
    }

    return item->prompt;
}

/**
* @brief  菜单项的有效编辑上下限（压力按当前单位动态计算，dot 按量程自动限制）
*/
static void menu_item_minmax(const menu_item_def_t *item, int32_t *min_value, int32_t *max_value)
{
    int32_t unit_code;
    int32_t dot;

    *min_value = item->min_value;
    *max_value = item->max_value;

    if (item->kind == MENU_KIND_CAL_PT)
    {
        menu_current_unit(2U, &unit_code, &dot);
        app_measure_display_limits(unit_code, dot, min_value, max_value);
        return;
    }

    if (item->kind != MENU_KIND_VALUE)
    {
        return;
    }

    if ((item->offset == (uint16_t)offsetof(dps_param_t, user_dot)) ||
        (item->offset == (uint16_t)offsetof(dps_param_t, factory_dot)))
    {
        unit_code = menu_item_unit_code(item);
        *min_value = 0;
        *max_value = (int32_t)app_measure_dot_limit(unit_code, s_work.range_low, s_work.range_high);
        return;
    }

    if (item->unit_src != 0U)
    {
        menu_current_unit(item->unit_src, &unit_code, &dot);
        app_measure_display_limits(unit_code, dot, min_value, max_value);
    }
}

/**
* @brief  菜单项显示值（压力类字段按当前单位换算）
*/
static int32_t menu_item_display_value(const menu_item_def_t *item, uint8_t *decimals,
                                       display_unit_t *unit)
{
    int32_t *field = menu_item_field(item);
    int32_t unit_code;
    int32_t dot;

    if (item->kind == MENU_KIND_CAL_PT)
    {
        menu_current_unit(2U, &unit_code, &dot);
        *decimals = (uint8_t)dot;
        *unit = app_menu_view_unit_from_code(unit_code);
        return app_measure_pressure_to_display((field != RT_NULL) ? *field : 0, unit_code, dot, RT_NULL);
    }

    if (item->unit_src != 0U)
    {
        menu_current_unit(item->unit_src, &unit_code, &dot);
        *decimals = (uint8_t)dot;
        *unit = app_menu_view_unit_from_code(unit_code);
        return app_measure_pressure_to_display((field != RT_NULL) ? *field : 0, unit_code, dot, RT_NULL);
    }

    *decimals = (item->decimals == 0xFFU) ? 0U : item->decimals;
    *unit = DISPLAY_UNIT_NONE;
    return (field != RT_NULL) ? *field : 0;
}

/**
* @brief  把显示值写回菜单项（压力类字段换回 kPa）
*/
static void menu_item_store_value(const menu_item_def_t *item, int32_t display_value)
{
    int32_t *field = menu_item_field(item);
    int32_t unit_code;
    int32_t dot;

    if (item->offset == MENU_OFFSET_TRANSIENT)
    {
        s_restore_factory = (display_value != 0);
        return;
    }

    if (field == RT_NULL)
    {
        return;
    }

    if (item->unit_src != 0U)
    {
        menu_current_unit(item->unit_src, &unit_code, &dot);
        *field = app_measure_display_to_pressure(display_value, unit_code, dot);
    }
    else
    {
        *field = display_value;
    }
}

static void menu_cal_recompute_points(void)
{
    param_recalc_cal_points(&s_work);
}

/**
* @brief  单位或量程变化后按 5 位显示上限自动夹紧 user_dot/factory_dot
*/
static void menu_clamp_dots(void)
{
    uint8_t limit;

    limit = app_measure_dot_limit(s_work.user_unit, s_work.range_low, s_work.range_high);
    if (s_work.user_dot > (int32_t)limit)
    {
        s_work.user_dot = (int32_t)limit;
    }

    limit = app_measure_dot_limit(s_work.factory_unit, s_work.range_low, s_work.range_high);
    if (s_work.factory_dot > (int32_t)limit)
    {
        s_work.factory_dot = (int32_t)limit;
    }
}

/*------------------------------------------提示/状态切换--------------------------------------*/
static void menu_report_error(int code, const char *detail)
{
    if (code < 0)
    {
        code = -code;
    }
    if (code > 9)
    {
        code = 9;
    }

    rt_kprintf("menu: error E-%d %s\r\n", code, (detail != RT_NULL) ? detail : "");

    s_feedback_ok = false;
    s_feedback_code = (int8_t)code;
    s_feedback_detail = detail;
    s_feedback_ticks = MENU_FEEDBACK_TICKS;
    if (s_state == MENU_STATE_CHOICE)
    {
        /* End=SAVE 失败：回到菜单浏览并保留工作副本；PV 清零失败：留在选择页 */
        s_feedback_return = (s_choice_kind == MENU_CHOICE_END) ? MENU_STATE_BROWSE : MENU_STATE_CHOICE;
    }
    else
    {
        s_feedback_return = (s_state == MENU_STATE_NORMAL) ? MENU_STATE_NORMAL : MENU_STATE_BROWSE;
    }
    if ((s_state == MENU_STATE_CAL_POINT) || (s_state == MENU_STATE_FIT_EDIT))
    {
        app_cal_set_menu_cal_active(false);
    }
    s_state = MENU_STATE_FEEDBACK;
    s_state_ticks = 0U;
}

static void menu_report_saved(void)
{
    s_feedback_ok = true;
    s_feedback_code = 0;
    s_feedback_detail = RT_NULL;
    s_feedback_ticks = MENU_FEEDBACK_TICKS;
    s_feedback_return = MENU_STATE_NORMAL;
    s_state = MENU_STATE_FEEDBACK;
    s_state_ticks = 0U;
}

static void menu_enter_normal(void)
{
    app_cal_set_menu_cal_active(false);
    s_state = MENU_STATE_NORMAL;
    s_state_ticks = 0U;
    s_work_active = false;
    s_restore_factory = false;
    s_blink_hide = false;
    s_blink_ticks = 0U;
    rt_kprintf("menu: exit to normal\r\n");
}

static void menu_enter_level(menu_level_t level)
{
    if (!s_work_active)
    {
        s_work = *param_get();
        s_work_seq = param_sequence();
        s_work_active = true;
        s_restore_factory = false;
    }
    app_cal_set_menu_cal_active(false);

    s_item_index = 0U;
    menu_build_visible(level);
    s_state = MENU_STATE_BROWSE;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
    s_blink_hide = false;
    rt_kprintf("menu: level %u\r\n", (unsigned int)level);
}

static void menu_enter_choice(menu_choice_kind_t kind)
{
    s_choice_kind = kind;
    s_choice_index = 0U;
    s_state = MENU_STATE_CHOICE;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;

    if (kind == MENU_CHOICE_PVZERO)
    {
        rt_kprintf("menu: pv zero\r\n");
    }
}

static void menu_enter_edit(void)
{
    const menu_item_def_t *item = menu_current_item();
    int32_t *field;

    if (item == RT_NULL)
    {
        return;
    }

    if (item->kind == MENU_KIND_END)
    {
        menu_enter_choice(MENU_CHOICE_END);
        return;
    }

    if (item->kind == MENU_KIND_CAL_PT)
    {
        uint8_t idx = item->point_index;

        if (!app_cal_menu_cal_acquire())
        {
            rt_kprintf("menu: cal busy, cannot start AdL~AdH\r\n");
            menu_report_error(3, "CAL BUSY");
            return;
        }

        if (s_work.cal_point_count < PARAM_CAL_POINTS_MIN)
        {
            s_work.cal_point_count = PARAM_CAL_POINTS_MIN;
        }
        if (idx == MENU_POINT_LAST)
        {
            idx = (uint8_t)(s_work.cal_point_count - 1U);
        }
        s_cal_index = idx;
        s_cal_phase = 0U;
        s_cal_raw = 0;

        {
            int32_t unit_code;
            int32_t dot;
            menu_current_unit(2U, &unit_code, &dot);
            s_cal_edit_value = app_measure_pressure_to_display(s_work.cal_point_pressure[idx],
                                                               unit_code, dot, RT_NULL);
            s_edit_value = s_cal_edit_value;
        }

        s_state = MENU_STATE_CAL_POINT;
        s_state_ticks = 0U;
        s_blink_ticks = 0U;
        rt_kprintf("menu: cal point %u\r\n", (unsigned int)(idx + 1U));
        return;
    }

#if DPS_USING_SENSOR_FIT
    if (item->kind == MENU_KIND_FIT)
    {
        if (!app_cal_menu_cal_acquire())
        {
            rt_kprintf("menu: cal busy, cannot start P97\r\n");
            menu_report_error(3, "CAL BUSY");
            return;
        }

        s_fit_phase = MENU_FIT_COUNT;
        s_fit_count = APP_MENU_FIT_POINTS_DEFAULT;
        s_fit_index = 0U;
        s_edit_value = 0;
        s_state = MENU_STATE_FIT_EDIT;
        s_state_ticks = 0U;
        rt_kprintf("menu: fit cal, points=%u\r\n", (unsigned int)s_fit_count);
        return;
    }

    if (item->kind == MENU_KIND_TCAL)
    {
        int32_t t_01c;

        if (!sensor_get_temperature(&t_01c))
        {
            rt_kprintf("menu: tcal unavailable, no temperature\r\n");
            menu_report_error(3, "NO TEMP");
            return;
        }

        s_tcal_phase = MENU_TCAL_COUNT_M;
        s_tcal_m = APP_MENU_FIT_POINTS_DEFAULT;
        s_tcal_n = APP_MENU_TCAL_N_DEFAULT;
        s_tcal_ti = 0U;
        s_tcal_pi = 0U;
        s_state = MENU_STATE_TCAL_EDIT;
        s_state_ticks = 0U;
        rt_kprintf("menu: tcal cal, points=%u temps=%u\r\n",
                   (unsigned int)s_tcal_m, (unsigned int)s_tcal_n);
        return;
    }
#endif

    if (item->kind == MENU_KIND_ENUM)
    {
        if (item->offset == MENU_OFFSET_TRANSIENT)
        {
            /* rSt */
            s_edit_enum_index = s_restore_factory ? 1U : 0U;
        }
        else
        {
            field = menu_item_field(item);
            s_edit_enum_index = menu_enum_index_of(item->enum_id, (field != RT_NULL) ? *field : 0);
        }
        s_state = MENU_STATE_EDIT;
        s_state_ticks = 0U;
        s_blink_ticks = 0U;
        return;
    }

    /* MENU_KIND_VALUE */
    {
        int32_t unit_code;
        int32_t dot;

        if (item->unit_src != 0U)
        {
            menu_current_unit(item->unit_src, &unit_code, &dot);
            s_edit_decimals = (uint8_t)dot;
            s_edit_unit = app_menu_view_unit_from_code(unit_code);
            s_edit_value = app_measure_pressure_to_display(*menu_item_field(item), unit_code, dot, RT_NULL);
        }
        else
        {
            s_edit_decimals = (item->decimals == 0xFFU) ? 0U : item->decimals;
            s_edit_unit = DISPLAY_UNIT_NONE;
            s_edit_value = *menu_item_field(item);
        }

        s_edit_signed = (item->min_value < 0);
        s_edit_cursor = 0U;
        {
            int32_t min_value;
            int32_t max_value;

            menu_item_minmax(item, &min_value, &max_value);
            s_edit_signed = (min_value < 0);
            if (s_edit_value < min_value)
            {
                s_edit_value = min_value;
            }
            if (s_edit_value > max_value)
            {
                s_edit_value = max_value;
            }
        }

        s_state = MENU_STATE_EDIT;
        s_state_ticks = 0U;
        s_blink_ticks = 0U;
        rt_kprintf("menu: edit %s value=%d\r\n", item->prompt, (int)s_edit_value);
    }
}

/*------------------------------------------工作副本提交--------------------------------------*/
static void menu_commit_work(void)
{
    param_status_t status;

    if (app_cal_active_owner() == APP_CAL_OWNER_HOST)
    {
        rt_kprintf("menu: save rejected, host calibration busy\r\n");
        menu_report_error(3, "CAL BUSY");
        return;
    }

    if (s_restore_factory)
    {
        if (param_sequence() != s_work_seq)
        {
            rt_kprintf("menu: save conflict (params changed)\r\n");
            menu_report_error(2, "CONFLICT");
            return;
        }
        status = param_factory_reset();
        if (status == PARAM_OK)
        {
            app_measure_reset();
        }
    }
    else
    {
        if (!param_validate(&s_work))
        {
            rt_kprintf("menu: save rejected, invalid parameters\r\n");
            menu_report_error(3, "INVALID");
            return;
        }
        status = param_commit_checked(&s_work, s_work_seq);
        if (status == PARAM_OK)
        {
            app_measure_reset();                /* 滤波/换算参数变了，重新建立状态 */
        }
    }

    if (status == PARAM_OK)
    {
        s_work_seq = param_sequence();
        rt_kprintf("menu: param save ok\r\n");
        menu_report_saved();
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)status);
        menu_report_error((status == PARAM_ERR_CONFLICT) ? 2 : (int)status,
                          (status == PARAM_ERR_CONFLICT) ? "CONFLICT" : "SAVE FAIL");
    }
}

/*------------------------------------------键盘数值工具--------------------------------------*/
static int32_t menu_digit_add(int32_t value, int32_t place, int32_t delta)
{
    int32_t digit;
    int32_t next;

    if ((value < 0) || (place <= 0))
    {
        return value;
    }

    digit = (value / place) % 10;
    next = digit + delta;
    if (next < 0)
    {
        next += 10;
    }
    if (next > 9)
    {
        next -= 10;
    }

    return value + ((next - digit) * place);
}

static int32_t menu_repeat_step(uint16_t held_ticks)
{
    if (held_ticks >= MENU_REPEAT_STEP3_TICKS)
    {
        return 1000;
    }
    if (held_ticks >= MENU_REPEAT_STEP2_TICKS)
    {
        return 100;
    }
    if (held_ticks >= MENU_REPEAT_STEP1_TICKS)
    {
        return 10;
    }

    return 1;
}

/*------------------------------------------PV 清零------------------------------------------*/
static void menu_pvzero_confirm(void)
{
    dps_param_t *stage;
    int32_t pressure = 0;
    param_status_t status;

    if (s_choice_index == 0U)
    {
        menu_enter_normal();
        return;
    }

    if (s_choice_index == 1U)
    {
        if (!sensor_calibration_valid(param_get()))
        {
            rt_kprintf("menu: zero failed, not calibrated\r\n");
            menu_report_error(4, "NOT CAL");
            return;
        }
        if (sensor_get_last_pressure(&pressure) != SENSOR_OK)
        {
            rt_kprintf("menu: zero failed, no sample\r\n");
            menu_report_error(3, "NO SAMPLE");
            return;
        }
    }
    else if (param_get()->zero_backup_valid == 0)
    {
        rt_kprintf("menu: zero reset unavailable\r\n");
        menu_enter_normal();
        return;
    }

    /* 事务式写入零点：保存失败时 RAM 仍保持原零点与备份 */
    stage = param_stage_lock();
    if (s_choice_index == 1U)
    {
        stage->zero_offset_backup = stage->zero_offset;
        stage->zero_backup_valid = 1;
        stage->zero_offset = pressure;
        rt_kprintf("menu: zero offset=%d backup=%d\r\n",
                   (int)stage->zero_offset, (int)stage->zero_offset_backup);
    }
    else
    {
        stage->zero_offset = stage->zero_offset_backup;
        stage->zero_backup_valid = 0;
        rt_kprintf("menu: zero reset to %d\r\n", (int)stage->zero_offset);
    }
    status = param_stage_commit();

    if (status == PARAM_OK)
    {
        app_measure_reset();
        menu_report_saved();
    }
    else
    {
        menu_report_error((int)status, "SAVE FAIL");
    }
}

/*------------------------------------------校正点 AdL~AdH---------------------------------------*/
/**
* @brief  校正点页当前是否显示 A/D 值（采集/稳定阶段或交替显示的 A/D 半周期）
*/
static bool menu_cal_show_raw(void)
{
    if (s_cal_phase != 0U)
    {
        return true;
    }

    return (((rt_tick_get() / rt_tick_from_millisecond(1000)) & 1U) != 0U);
}

/**
* @brief  校正点压力序列是否满足 dPL→dPH 的单调方向（升或降都可）
*/
static bool menu_cal_point_order_ok(void)
{
    int32_t n = s_work.cal_point_count;
    int32_t dir;
    int32_t i;

    if ((n < 2) || (n > PARAM_CAL_POINTS_MAX))
    {
        return false;
    }
    if (s_work.range_low == s_work.range_high)
    {
        return false;
    }
    if ((s_work.cal_point_pressure[0] != s_work.range_low) ||
        (s_work.cal_point_pressure[n - 1] != s_work.range_high))
    {
        return false;
    }

    dir = (s_work.range_high > s_work.range_low) ? 1 : -1;
    for (i = 1; i < n; i++)
    {
        int32_t delta = s_work.cal_point_pressure[i] - s_work.cal_point_pressure[i - 1];

        if ((dir > 0) ? (delta <= 0) : (delta >= 0))
        {
            return false;
        }
    }

    return true;
}

static void menu_cal_enter_point(uint8_t idx)
{
    int32_t unit_code;
    int32_t dot;

    s_cal_index = idx;
    s_cal_phase = 0U;
    s_cal_raw = 0;

    menu_current_unit(2U, &unit_code, &dot);
    s_cal_edit_value = app_measure_pressure_to_display(s_work.cal_point_pressure[idx],
                                                       unit_code, dot, RT_NULL);
    s_edit_value = s_cal_edit_value;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
}

static void menu_cal_start_capture(void)
{
    app_cal_status_t status = app_cal_acquire_start(APP_CAL_SRC_RAW, MENU_FIT_SAMPLE_TIMEOUT_MS);

    if (status != APP_CAL_OK)
    {
        rt_kprintf("menu: cal acquire start failed (%d)\r\n", (int)status);
        return;
    }

    s_cal_phase = 1U;
    rt_kprintf("menu: cal point %u sampling\r\n", (unsigned int)(s_cal_index + 1U));
}

static bool menu_cal_point_editable(uint8_t idx)
{
    return (idx > 0U) && ((int32_t)idx < (s_work.cal_point_count - 1));
}

static void menu_cal_finish(void)
{
#if DPS_USING_SENSOR_FIT
    sensor_cal_model_t model;
    sensor_cal_status_t fit_status;
    int32_t max_err = -1;
    int32_t n = s_work.cal_point_count;
    int32_t i;

    if ((n < 2) || (n > PARAM_CAL_POINTS_MAX))
    {
        n = 2;
    }

    for (i = 0; i < n; i++)
    {
        s_cal_p_kpa[i] = s_work.cal_point_pressure[i];
    }

    /* 需求允许 AdL>Ad1>...>AdH 的单调递减标定：拟合前把压力与对应原始码一起翻成升序 */
    if (s_cal_p_kpa[0] > s_cal_p_kpa[n - 1])
    {
        for (i = 0; i < (n / 2); i++)
        {
            int32_t tp = s_cal_p_kpa[i];
            int32_t tr = s_cal_raws[i];

            s_cal_p_kpa[i] = s_cal_p_kpa[n - 1 - i];
            s_cal_p_kpa[n - 1 - i] = tp;
            s_cal_raws[i] = s_cal_raws[n - 1 - i];
            s_cal_raws[n - 1 - i] = tr;
        }
    }

    fit_status = sensor_cal_fit_single(s_cal_p_kpa, s_cal_raws, (uint8_t)n, &model, &max_err);
    if (fit_status != SENSOR_CAL_OK)
    {
        rt_kprintf("menu: cal fit invalid (%d), err=%d\r\n", (int)fit_status, (int)max_err);
        app_cal_set_menu_cal_active(false);
        menu_report_error(4, "FIT FAIL");
        return;
    }

    rt_kprintf("menu: cal fit ok m=%u err=%d\r\n", (unsigned int)model.m, (int)max_err);
    sensor_cal_model_store(&s_work, &model);
    s_work.zero_offset = 0;
    s_work.zero_backup_valid = 0;

    app_cal_set_menu_cal_active(false);
    s_state = MENU_STATE_BROWSE;
    s_state_ticks = 0U;
#else
    app_cal_set_menu_cal_active(false);
    menu_enter_normal();
#endif
}

static void menu_cal_confirm(void)
{
    if (s_cal_phase == 0U)
    {
        /* 显示压力值时：先保存可编辑的中间点压力；A/D 交替半周期不改压力 */
        if (!menu_cal_show_raw() && menu_cal_point_editable(s_cal_index))
        {
            int32_t unit_code;
            int32_t dot;
            int32_t old_value = s_work.cal_point_pressure[s_cal_index];

            menu_current_unit(2U, &unit_code, &dot);
            s_work.cal_point_pressure[s_cal_index] =
                app_measure_display_to_pressure(s_edit_value, unit_code, dot);
            if (!menu_cal_point_order_ok())
            {
                s_work.cal_point_pressure[s_cal_index] = old_value;
                rt_kprintf("menu: cal point pressure not monotonic\r\n");
                menu_report_error(3, "RANGE");
                return;
            }
        }
        menu_cal_start_capture();
        return;
    }

    if (s_cal_phase == 1U)
    {
        return;                                     /* 采集中：等待稳定 */
    }

    /* 已稳定，SET 确认 */
    {
        int32_t n = s_work.cal_point_count;

        if ((n < 2) || (n > PARAM_CAL_POINTS_MAX))
        {
            n = 2;
        }

        s_cal_raws[s_cal_index] = s_cal_raw;
        rt_kprintf("menu: cal point %u raw=%d pressure=%d\r\n",
                   (unsigned int)(s_cal_index + 1U), (int)s_cal_raw,
                   (int)s_work.cal_point_pressure[s_cal_index]);

        if ((int32_t)(s_cal_index + 1U) < n)
        {
            menu_cal_enter_point((uint8_t)(s_cal_index + 1U));
        }
        else
        {
            menu_cal_finish();
        }
    }
}

static void menu_cal_poll(void)
{
    int32_t raw;
    app_cal_status_t status;

    if (s_cal_phase != 1U)
    {
        return;
    }

    status = app_cal_acquire_poll(&raw);
    if (status == APP_CAL_BUSY)
    {
        return;
    }

    if (status == APP_CAL_OK)
    {
        s_cal_raw = raw;
        s_cal_phase = 2U;
        rt_kprintf("menu: cal point %u stable raw=%d\r\n",
                   (unsigned int)(s_cal_index + 1U), (int)raw);
    }
    else
    {
        s_cal_phase = 0U;
        rt_kprintf("menu: cal point %u sample failed (%d)\r\n",
                   (unsigned int)(s_cal_index + 1U), (int)status);
    }
}

/*------------------------------------------P96/P97 原有流程（写入 s_work）----------------------*/
#if DPS_USING_SENSOR_FIT
static const char *menu_tcal_fail_text(app_cal_fail_t fail)
{
    const char *text = "invalid data";

    switch (fail)
    {
    case APP_CAL_FAIL_PRESSURE_UNSET:  text = "pressure not set"; break;
    case APP_CAL_FAIL_PRESSURE_ORDER:  text = "pressure must increase"; break;
    case APP_CAL_FAIL_TEMP_ORDER:      text = "temperature order changed"; break;
    case APP_CAL_FAIL_TEMP_STEP:       text = "temperature too close, need >= 5.0C"; break;
    case APP_CAL_FAIL_RAW_DIRECTION:   text = "raw direction changed"; break;
    case APP_CAL_FAIL_RAW_SPAN:        text = "raw span too small"; break;
    case APP_CAL_FAIL_SOURCE:          text = "temperature invalid"; break;
    case APP_CAL_FAIL_INCOMPLETE:      text = "grid incomplete"; break;
    default: break;
    }

    return text;
}

static void menu_tcal_log_fail(const char *stage, app_cal_status_t status)
{
    if (status == APP_CAL_ERR_TIMEOUT)
    {
        rt_kprintf("menu: tcal %s timeout, press SET to retry\r\n", stage);
    }
    else if (status == APP_CAL_ERR_DATA)
    {
        rt_kprintf("menu: tcal %s rejected: %s\r\n", stage, menu_tcal_fail_text(app_cal_last_fail()));
    }
    else
    {
        rt_kprintf("menu: tcal %s failed (%d)\r\n", stage, (int)status);
    }
}

static void menu_tcal_enter_temp(void)
{
    s_tcal_phase = MENU_TCAL_TEMP;
    s_state_ticks = 0U;
    rt_kprintf("menu: tcal temp %u/%u, soak then press SET\r\n",
               (unsigned int)(s_tcal_ti + 1U), (unsigned int)s_tcal_n);
}

static void menu_tcal_enter_point(uint8_t pi)
{
    const sensor_cal_grid_t *grid = app_cal_grid();

    s_tcal_pi = pi;
    s_tcal_phase = MENU_TCAL_POINT;
    s_state_ticks = 0U;

    if (s_tcal_ti == 0U)
    {
        s_edit_value = 0;
    }
    else
    {
        s_edit_value = (grid != RT_NULL) ? (grid->p[pi] / 10) : 0;
    }

    rt_kprintf("menu: tcal point %u-%u, pressure=%d\r\n",
               (unsigned int)(s_tcal_ti + 1U), (unsigned int)(pi + 1U), (int)s_edit_value);
}

static void menu_tcal_adjust(int32_t direction, int32_t step)
{
    int32_t next;

    if (s_tcal_phase == MENU_TCAL_COUNT_M)
    {
        next = (int32_t)s_tcal_m + ((direction > 0) ? 1 : -1);
        if ((next >= (int32_t)APP_MENU_FIT_POINTS_MIN) && (next <= (int32_t)APP_MENU_FIT_POINTS_MAX))
        {
            s_tcal_m = (uint8_t)next;
        }
    }
    else if (s_tcal_phase == MENU_TCAL_COUNT_N)
    {
        next = (int32_t)s_tcal_n + ((direction > 0) ? 1 : -1);
        if ((next >= (int32_t)APP_MENU_TCAL_N_MIN) && (next <= (int32_t)APP_MENU_TCAL_N_MAX))
        {
            s_tcal_n = (uint8_t)next;
        }
    }
    else if ((s_tcal_phase == MENU_TCAL_POINT) && (s_tcal_ti == 0U))
    {
        next = s_edit_value + ((direction > 0) ? step : -step);
        if (next < 0)
        {
            next = 0;
        }
        if (next > (SENSOR_PRESSURE_MAX / 10))
        {
            next = (SENSOR_PRESSURE_MAX / 10);
        }
        s_edit_value = next;
    }
    else
    {
        return;
    }

    s_state_ticks = 0U;
}

static void menu_tcal_confirm(void)
{
    app_cal_status_t status;

    s_state_ticks = 0U;

    if (s_tcal_phase == MENU_TCAL_COUNT_M)
    {
        s_tcal_phase = MENU_TCAL_COUNT_N;
        rt_kprintf("menu: tcal points=%u temps=%u\r\n",
                   (unsigned int)s_tcal_m, (unsigned int)s_tcal_n);
        return;
    }

    if (s_tcal_phase == MENU_TCAL_COUNT_N)
    {
        status = app_cal_begin(APP_CAL_OWNER_MENU, s_tcal_m, s_tcal_n);
        if (status != APP_CAL_OK)
        {
            rt_kprintf("menu: tcal start failed (%d)\r\n", (int)status);
            menu_report_error(3, "CAL BUSY");
            return;
        }

        s_tcal_ti = 0U;
        menu_tcal_enter_temp();
        return;
    }

    if (s_tcal_phase == MENU_TCAL_TEMP)
    {
        status = app_cal_temp_capture_start(APP_CAL_OWNER_MENU, s_tcal_ti);
        if (status != APP_CAL_OK)
        {
            menu_tcal_log_fail("temp", status);
            return;
        }

        s_tcal_phase = MENU_TCAL_TEMP_WAIT;
        rt_kprintf("menu: tcal temp %u sampling\r\n", (unsigned int)(s_tcal_ti + 1U));
        return;
    }

    if (s_tcal_phase != MENU_TCAL_POINT)
    {
        return;
    }

    if (s_tcal_ti == 0U)
    {
        (void)app_cal_set_pressure(APP_CAL_OWNER_MENU, s_tcal_pi, s_edit_value * 10);
    }

    status = app_cal_point_capture_start(APP_CAL_OWNER_MENU, s_tcal_pi, s_tcal_ti);
    if (status != APP_CAL_OK)
    {
        menu_tcal_log_fail("point", status);
        return;
    }

    s_tcal_phase = MENU_TCAL_POINT_WAIT;
    rt_kprintf("menu: tcal point %u-%u sampling\r\n",
               (unsigned int)(s_tcal_ti + 1U), (unsigned int)(s_tcal_pi + 1U));
}

static void menu_tcal_finish(void)
{
    sensor_cal_model_t model;
    sensor_cal_status_t fit_status;
    const sensor_cal_grid_t *grid;
    int32_t max_err = -1;
    uint8_t i;
    uint8_t j;

    fit_status = app_cal_fit(&model, &max_err);
    if (fit_status != SENSOR_CAL_OK)
    {
        rt_kprintf("menu: tcal fit invalid (%d), err=%d\r\n", (int)fit_status, (int)max_err);
        (void)app_cal_abort(APP_CAL_OWNER_MENU);
        menu_report_error(4, "FIT FAIL");
        return;
    }

    grid = app_cal_grid();
    rt_kprintf("menu: tcal fit ok m=%u n=%u err=%d\r\n",
               (unsigned int)model.m, (unsigned int)model.n, (int)max_err);

    for (j = 0U; (grid != RT_NULL) && (j < grid->t_count); j++)
    {
        for (i = 0U; i < grid->p_count; i++)
        {
            rt_kprintf("cal: %d,%d,%d\r\n",
                       (int)(grid->p[i] / 10), (int)grid->t[j], (int)grid->raw[i][j]);
        }
    }

    /* 写入菜单工作副本，结束会话；保存由 End=SAVE 统一完成 */
    sensor_cal_model_store(&s_work, &model);
    s_work.zero_offset = 0;
    s_work.zero_backup_valid = 0;
    (void)app_cal_abort(APP_CAL_OWNER_MENU);

    s_state = MENU_STATE_BROWSE;
    s_state_ticks = 0U;
}

static void menu_tcal_poll(void)
{
    const sensor_cal_grid_t *grid;
    app_cal_status_t status;

    if (s_tcal_phase == MENU_TCAL_TEMP_WAIT)
    {
        status = app_cal_temp_capture_poll();
        if (status == APP_CAL_BUSY)
        {
            return;
        }

        s_tcal_phase = MENU_TCAL_TEMP;
        if (status != APP_CAL_OK)
        {
            menu_tcal_log_fail("temp", status);
            return;
        }

        grid = app_cal_grid();
        rt_kprintf("menu: tcal temp %u = %d (0.1C)\r\n",
                   (unsigned int)(s_tcal_ti + 1U),
                   (grid != RT_NULL) ? (int)grid->t[s_tcal_ti] : 0);
        menu_tcal_enter_point(0U);
        return;
    }

    if (s_tcal_phase != MENU_TCAL_POINT_WAIT)
    {
        return;
    }

    status = app_cal_point_capture_poll();
    if (status == APP_CAL_BUSY)
    {
        return;
    }

    s_tcal_phase = MENU_TCAL_POINT;
    if (status != APP_CAL_OK)
    {
        menu_tcal_log_fail("point", status);
        return;
    }

    grid = app_cal_grid();
    rt_kprintf("menu: tcal point %u-%u raw=%d pressure=%d\r\n",
               (unsigned int)(s_tcal_ti + 1U), (unsigned int)(s_tcal_pi + 1U),
               (grid != RT_NULL) ? (int)grid->raw[s_tcal_pi][s_tcal_ti] : 0, (int)s_edit_value);

    if ((uint8_t)(s_tcal_pi + 1U) < s_tcal_m)
    {
        menu_tcal_enter_point((uint8_t)(s_tcal_pi + 1U));
    }
    else if ((uint8_t)(s_tcal_ti + 1U) < s_tcal_n)
    {
        s_tcal_ti++;
        menu_tcal_enter_temp();
    }
    else
    {
        menu_tcal_finish();
    }
}

static void menu_tcal_cancel(void)
{
    (void)app_cal_abort(APP_CAL_OWNER_MENU);
    rt_kprintf("menu: tcal cal cancelled\r\n");
    s_state = MENU_STATE_BROWSE;
    s_state_ticks = 0U;
}

static void menu_fit_cancel(void)
{
    app_cal_set_menu_cal_active(false);
    rt_kprintf("menu: fit cal cancelled\r\n");
    s_state = MENU_STATE_BROWSE;
    s_state_ticks = 0U;
}

static void menu_fit_adjust(int32_t direction, int32_t step)
{
    int32_t next;

    if (s_fit_phase == MENU_FIT_COUNT)
    {
        next = (int32_t)s_fit_count + ((direction > 0) ? 1 : -1);
        if ((next >= (int32_t)APP_MENU_FIT_POINTS_MIN) && (next <= (int32_t)APP_MENU_FIT_POINTS_MAX))
        {
            s_fit_count = (uint8_t)next;
        }
    }
    else
    {
        next = s_edit_value + ((direction > 0) ? step : -step);
        if (next < 0)
        {
            next = 0;
        }
        if (next > (SENSOR_PRESSURE_MAX / 10))
        {
            next = (SENSOR_PRESSURE_MAX / 10);
        }
        s_edit_value = next;
    }

    s_state_ticks = 0U;
}

static void menu_fit_finish(void)
{
    sensor_cal_model_t model;
    sensor_cal_status_t fit_status;
    int32_t max_err = -1;
    uint8_t i;

    for (i = 0U; i < s_fit_count; i++)
    {
        s_fit_p_kpa[i] = s_fit_p[i] * 10;
    }

    fit_status = sensor_cal_fit_single(s_fit_p_kpa, s_fit_raw, s_fit_count, &model, &max_err);
    if (fit_status != SENSOR_CAL_OK)
    {
        rt_kprintf("menu: fit invalid (%d), err=%d\r\n", (int)fit_status, (int)max_err);
        app_cal_set_menu_cal_active(false);
        menu_report_error(4, "FIT FAIL");
        return;
    }

    rt_kprintf("menu: fit ok m=%u err=%d\r\n", (unsigned int)model.m, (int)max_err);
    sensor_cal_model_store(&s_work, &model);
    s_work.zero_offset = 0;
    s_work.zero_backup_valid = 0;

    app_cal_set_menu_cal_active(false);
    s_state = MENU_STATE_BROWSE;
    s_state_ticks = 0U;
}

static void menu_fit_confirm(void)
{
    int32_t raw;

    s_state_ticks = 0U;

    if (s_fit_phase == MENU_FIT_COUNT)
    {
        if ((s_fit_count < APP_MENU_FIT_POINTS_MIN) || (s_fit_count > APP_MENU_FIT_POINTS_MAX))
        {
            return;
        }
        s_fit_phase = MENU_FIT_POINT;
        s_fit_index = 0U;
        s_edit_value = 0;
        return;
    }

    if (app_cal_acquire_wait(APP_CAL_SRC_RAW, MENU_FIT_SAMPLE_TIMEOUT_MS, &raw) != APP_CAL_OK)
    {
        rt_kprintf("menu: fit point %u sample timeout\r\n", (unsigned int)(s_fit_index + 1U));
        return;
    }

    s_fit_p[s_fit_index] = (int16_t)s_edit_value;
    s_fit_raw[s_fit_index] = raw;

    if ((uint8_t)(s_fit_index + 1U) < s_fit_count)
    {
        s_fit_index++;
        s_edit_value = 0;
        return;
    }

    menu_fit_finish();
}

static void menu_log_model(void)
{
    sensor_cal_model_t model;
    int32_t p_lo;
    int32_t p_hi;

    sensor_cal_model_load(param_get(), &model);
    if (!sensor_cal_model_is_valid(&model))
    {
        rt_kprintf("menu: cal model none\r\n");
        return;
    }

    p_lo = (model.p_center - model.p_half) / 10;
    p_hi = (model.p_center + model.p_half) / 10;
    rt_kprintf("menu: cal model m=%u n=%u p=[%d..%d] 0.01MPa\r\n",
               (unsigned int)model.m, (unsigned int)model.n, (int)p_lo, (int)p_hi);
}
#endif /* DPS_USING_SENSOR_FIT */

/*------------------------------------------菜单动作------------------------------------------*/
static void menu_cycle_sho(int32_t dir)
{
    dps_param_t *stage;
    param_status_t status;
    int32_t next;

    stage = param_stage_lock();
    next = stage->display_sho + ((dir > 0) ? 1 : -1);

    if (next < 0)
    {
        next = 2;
    }
    if (next > 2)
    {
        next = 0;
    }

    stage->display_sho = next;
    status = param_stage_commit();
    if (status != PARAM_OK)
    {
        rt_kprintf("menu: sho save failed %d\r\n", (int)status);
    }
    s_state_ticks = 0U;
}

static void menu_browse_move(int32_t dir)
{
    if (s_visible_count == 0U)
    {
        return;
    }

    if (dir > 0)
    {
        s_item_index = (uint8_t)((s_item_index + 1U) % s_visible_count);
    }
    else
    {
        s_item_index = (s_item_index == 0U) ? (uint8_t)(s_visible_count - 1U)
                                             : (uint8_t)(s_item_index - 1U);
    }

    s_state_ticks = 0U;
}

static void menu_edit_confirm(void)
{
    const menu_item_def_t *item = menu_current_item();

    if (item == RT_NULL)
    {
        s_state = MENU_STATE_BROWSE;
        return;
    }

    if (item->kind == MENU_KIND_ENUM)
    {
        int32_t value = menu_enum_value(item->enum_id, s_edit_enum_index);

        if (item->offset == MENU_OFFSET_TRANSIENT)
        {
            s_restore_factory = (value != 0);
        }
        else
        {
            *menu_item_field(item) = value;
        }

        if (item->enum_id == MENU_ENUM_LIN)
        {
            uint8_t i;

            menu_cal_recompute_points();
            menu_build_visible(MENU_LEVEL_PRODUCTION);
            for (i = 0U; i < s_visible_count; i++)
            {
                if ((s_visible[i]->kind == MENU_KIND_ENUM) &&
                    (s_visible[i]->offset == (uint16_t)offsetof(dps_param_t, cal_point_count)))
                {
                    s_item_index = i;
                    break;
                }
            }
        }
        else if ((item->offset == (uint16_t)offsetof(dps_param_t, user_unit)) ||
                 (item->offset == (uint16_t)offsetof(dps_param_t, factory_unit)))
        {
            menu_clamp_dots();
        }
    }
    else
    {
        int32_t value = s_edit_value;
        int32_t min_value;
        int32_t max_value;

        menu_item_minmax(item, &min_value, &max_value);
        if (value < min_value)
        {
            value = min_value;
        }
        if (value > max_value)
        {
            value = max_value;
        }

        if (item->offset == (uint16_t)offsetof(dps_param_t, range_low))
        {
            int32_t kpa = app_measure_display_to_pressure(value, s_work.factory_unit, s_work.factory_dot);

            if (kpa == s_work.range_high)
            {
                rt_kprintf("menu: dPL must differ from dPH\r\n");
                menu_report_error(3, "RANGE");
                return;
            }
        }
        else if (item->offset == (uint16_t)offsetof(dps_param_t, range_high))
        {
            int32_t kpa = app_measure_display_to_pressure(value, s_work.factory_unit, s_work.factory_dot);

            if (kpa == s_work.range_low)
            {
                rt_kprintf("menu: dPH must differ from dPL\r\n");
                menu_report_error(3, "RANGE");
                return;
            }
        }
        else if (item->offset == (uint16_t)offsetof(dps_param_t, range_out_low))
        {
            int32_t kpa = app_measure_display_to_pressure(value, s_work.factory_unit, s_work.factory_dot);

            if (kpa == s_work.range_out_high)
            {
                rt_kprintf("menu: bSL must differ from bSH\r\n");
                menu_report_error(3, "RANGE");
                return;
            }
        }
        else if (item->offset == (uint16_t)offsetof(dps_param_t, range_out_high))
        {
            int32_t kpa = app_measure_display_to_pressure(value, s_work.factory_unit, s_work.factory_dot);

            if (kpa == s_work.range_out_low)
            {
                rt_kprintf("menu: bSH must differ from bSL\r\n");
                menu_report_error(3, "RANGE");
                return;
            }
        }

        menu_item_store_value(item, value);

        if ((item->offset == (uint16_t)offsetof(dps_param_t, range_low)) ||
            (item->offset == (uint16_t)offsetof(dps_param_t, range_high)))
        {
            if (item->offset == (uint16_t)offsetof(dps_param_t, range_low))
            {
                s_work.range_out_low = s_work.range_low;
            }
            else
            {
                s_work.range_out_high = s_work.range_high;
            }
            menu_cal_recompute_points();
            menu_clamp_dots();
        }
    }

    s_state = MENU_STATE_BROWSE;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
}

static void menu_up_action(int32_t step)
{
    const menu_item_def_t *item;

    s_view_dirty = true;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;

    switch (s_state)
    {
    case MENU_STATE_NORMAL:
        if (s_up_ticks < MENU_REPEAT_DELAY_TICKS)
        {
            menu_cycle_sho(1);
        }
        break;

    case MENU_STATE_PIN:
    {
        int32_t place = s_pow10[4U - s_pin_cursor];
        s_pin_value = menu_digit_add(s_pin_value, place, 1);
        break;
    }

    case MENU_STATE_BROWSE:
        menu_browse_move(1);
        break;

    case MENU_STATE_EDIT:
        item = menu_current_item();
        if (item == RT_NULL)
        {
            break;
        }
        if (item->kind == MENU_KIND_ENUM)
        {
            uint8_t n = menu_enum_count(item->enum_id);
            s_edit_enum_index = (uint8_t)((s_edit_enum_index + 1U) % n);
        }
        else
        {
            int32_t min_value;
            int32_t max_value;

            menu_item_minmax(item, &min_value, &max_value);
            if (s_edit_signed)
            {
                s_edit_value += step;
                if (s_edit_value > max_value)
                {
                    s_edit_value = max_value;
                }
            }
            else
            {
                int32_t place = s_pow10[s_edit_cursor];
                s_edit_value = menu_digit_add(s_edit_value, place, 1);
                if (s_edit_value > max_value)
                {
                    s_edit_value = max_value;
                }
                if (s_edit_value < min_value)
                {
                    s_edit_value = min_value;
                }
            }
        }
        break;

    case MENU_STATE_CAL_POINT:
        if ((s_cal_phase == 0U) && !menu_cal_show_raw() && menu_cal_point_editable(s_cal_index))
        {
            int32_t min_value;
            int32_t max_value;
            int32_t unit_code;
            int32_t dot;

            menu_current_unit(2U, &unit_code, &dot);
            app_measure_display_limits(unit_code, dot, &min_value, &max_value);
            s_edit_value += step;
            if (s_edit_value < min_value)
            {
                s_edit_value = min_value;
            }
            if (s_edit_value > max_value)
            {
                s_edit_value = max_value;
            }
        }
        break;

    case MENU_STATE_CHOICE:
        if (s_choice_kind == MENU_CHOICE_END)
        {
            s_choice_index = (uint8_t)((s_choice_index + 1U) % 2U);
        }
        else
        {
            s_choice_index = (uint8_t)((s_choice_index + 1U) % 3U);
        }
        break;

#if DPS_USING_SENSOR_FIT
    case MENU_STATE_FIT_EDIT:
        menu_fit_adjust(1, step);
        break;

    case MENU_STATE_TCAL_EDIT:
        menu_tcal_adjust(1, step);
        break;
#endif

    default:
        break;
    }
}

static void menu_down_short(void)
{
    const menu_item_def_t *item;

    s_view_dirty = true;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;

    switch (s_state)
    {
    case MENU_STATE_NORMAL:
        menu_cycle_sho(-1);
        break;

    case MENU_STATE_PIN:
        s_pin_cursor = (uint8_t)((s_pin_cursor + 1U) % 5U);
        break;

    case MENU_STATE_BROWSE:
        menu_browse_move(-1);
        break;

    case MENU_STATE_EDIT:
        item = menu_current_item();
        if (item == RT_NULL)
        {
            break;
        }
        if (item->kind == MENU_KIND_ENUM)
        {
            uint8_t n = menu_enum_count(item->enum_id);
            s_edit_enum_index = (s_edit_enum_index == 0U) ? (uint8_t)(n - 1U)
                                                      : (uint8_t)(s_edit_enum_index - 1U);
        }
        else if (s_edit_signed)
        {
            s_edit_value--;
            if (s_edit_value < item->min_value)
            {
                s_edit_value = item->min_value;
            }
        }
        else
        {
            s_edit_cursor = (uint8_t)((s_edit_cursor + 1U) % 5U);
        }
        break;

    case MENU_STATE_CAL_POINT:
        if ((s_cal_phase == 0U) && !menu_cal_show_raw() && menu_cal_point_editable(s_cal_index))
        {
            int32_t min_value;
            int32_t unit_code;
            int32_t dot;

            menu_current_unit(2U, &unit_code, &dot);
            app_measure_display_limits(unit_code, dot, &min_value, RT_NULL);
            s_edit_value--;
            if (s_edit_value < min_value)
            {
                s_edit_value = min_value;
            }
        }
        break;

    case MENU_STATE_CHOICE:
        if (s_choice_kind == MENU_CHOICE_END)
        {
            s_choice_index = (s_choice_index == 0U) ? 1U : 0U;
        }
        else
        {
            s_choice_index = (s_choice_index == 0U) ? 2U : (uint8_t)(s_choice_index - 1U);
        }
        break;

#if DPS_USING_SENSOR_FIT
    case MENU_STATE_FIT_EDIT:
        menu_fit_adjust(-1, 1);
        break;

    case MENU_STATE_TCAL_EDIT:
        menu_tcal_adjust(-1, 1);
        break;
#endif

    default:
        break;
    }
}

static void menu_down_long(int32_t step)
{
    const menu_item_def_t *item;

    s_view_dirty = true;
    s_blink_ticks = 0U;                 /* 长按连发调值时暂停闪烁，保持数值可见 */

    switch (s_state)
    {
    case MENU_STATE_PIN:
    {
        int32_t place = s_pow10[4U - s_pin_cursor];
        s_pin_value = menu_digit_add(s_pin_value, place, -1);
        s_state_ticks = 0U;
        break;
    }

    case MENU_STATE_EDIT:
        item = menu_current_item();
        if ((item != RT_NULL) && (item->kind == MENU_KIND_VALUE))
        {
            int32_t min_value;
            int32_t max_value;

            menu_item_minmax(item, &min_value, &max_value);
            if (s_edit_signed)
            {
                s_edit_value -= step;
                if (s_edit_value < min_value)
                {
                    s_edit_value = min_value;
                }
            }
            else
            {
                int32_t place = s_pow10[s_edit_cursor];
                s_edit_value = menu_digit_add(s_edit_value, place, -1);
                if (s_edit_value < min_value)
                {
                    s_edit_value = min_value;
                }
            }
        }
        s_state_ticks = 0U;
        break;

    case MENU_STATE_BROWSE:
        menu_browse_move(-1);
        break;

    case MENU_STATE_CAL_POINT:
        if ((s_cal_phase == 0U) && !menu_cal_show_raw() && menu_cal_point_editable(s_cal_index))
        {
            int32_t min_value;
            int32_t unit_code;
            int32_t dot;

            menu_current_unit(2U, &unit_code, &dot);
            app_measure_display_limits(unit_code, dot, &min_value, RT_NULL);
            s_edit_value -= step;
            if (s_edit_value < min_value)
            {
                s_edit_value = min_value;
            }
        }
        s_state_ticks = 0U;
        break;

#if DPS_USING_SENSOR_FIT
    case MENU_STATE_FIT_EDIT:
        menu_fit_adjust(-1, step);
        break;

    case MENU_STATE_TCAL_EDIT:
        menu_tcal_adjust(-1, step);
        break;
#endif

    default:
        break;
    }
}

static void menu_set_short(void)
{
    s_view_dirty = true;
    s_state_ticks = 0U;

    switch (s_state)
    {
    case MENU_STATE_NORMAL:
        s_pin_value = 0;
        s_pin_cursor = 0U;
        s_state = MENU_STATE_PIN;
        s_blink_ticks = 0U;
        rt_kprintf("menu: pin entry\r\n");
        break;

    case MENU_STATE_PIN:
        if (s_pin_value == 1)
        {
            menu_enter_level(MENU_LEVEL_NORMAL);
        }
        else if (s_pin_value == 16)
        {
            menu_enter_level(MENU_LEVEL_ADVANCED);
        }
        else if (s_pin_value == 66)
        {
            menu_enter_level(MENU_LEVEL_PRODUCTION);
        }
        else
        {
            rt_kprintf("menu: pin wrong\r\n");
            menu_enter_normal();
        }
        break;

    case MENU_STATE_BROWSE:
        menu_enter_edit();
        break;

    case MENU_STATE_EDIT:
        menu_edit_confirm();
        break;

    case MENU_STATE_CHOICE:
        if (s_choice_kind == MENU_CHOICE_PVZERO)
        {
            menu_pvzero_confirm();
        }
        else if (s_choice_index == 1U)
        {
            menu_commit_work();
        }
        else
        {
            menu_enter_normal();
        }
        break;

    case MENU_STATE_CAL_POINT:
        menu_cal_confirm();
        break;

#if DPS_USING_SENSOR_FIT
    case MENU_STATE_FIT_EDIT:
        menu_fit_confirm();
        break;

    case MENU_STATE_TCAL_EDIT:
        menu_tcal_confirm();
        break;
#endif

    default:
        break;
    }
}

static void menu_set_long(void)
{
    s_view_dirty = true;
    s_state_ticks = 0U;

    switch (s_state)
    {
    case MENU_STATE_NORMAL:
        menu_enter_choice(MENU_CHOICE_PVZERO);
        break;

    case MENU_STATE_PIN:
    case MENU_STATE_CHOICE:
        menu_enter_normal();
        break;

    case MENU_STATE_BROWSE:
        rt_kprintf("menu: cancel\r\n");
        menu_enter_normal();
        break;

    case MENU_STATE_EDIT:
        s_state = MENU_STATE_BROWSE;
        s_state_ticks = 0U;
        s_blink_ticks = 0U;
        rt_kprintf("menu: edit cancel\r\n");
        break;

    case MENU_STATE_CAL_POINT:
        app_cal_acquire_cancel();
        app_cal_set_menu_cal_active(false);
        s_state = MENU_STATE_BROWSE;
        s_state_ticks = 0U;
        rt_kprintf("menu: cal point cancel\r\n");
        break;

#if DPS_USING_SENSOR_FIT
    case MENU_STATE_FIT_EDIT:
        menu_fit_cancel();
        break;

    case MENU_STATE_TCAL_EDIT:
        menu_tcal_cancel();
        break;
#endif

    default:
        break;
    }
}

/*------------------------------------------按键扫描------------------------------------------*/
/**
* @brief  回退一次“按下即移位”：DOWN 长按触发减一时恢复原光标位置
* @retval 无
*/
static void menu_down_undo_move(void)
{
    if (s_state == MENU_STATE_PIN)
    {
        s_pin_cursor = (uint8_t)((s_pin_cursor + 4U) % 5U);
    }
    else if (s_state == MENU_STATE_EDIT)
    {
        s_edit_cursor = (uint8_t)((s_edit_cursor + 4U) % 5U);
    }
    else
    {
        /* 其它状态在按下时执行的就是实际动作，不需要回退 */
    }

    s_view_dirty = true;
}

static void menu_process_keys(void)
{
    bool set_press;
    bool up_press;
    bool down_press;

    if (s_state == MENU_STATE_FEEDBACK)
    {
        s_set_held = false;
        s_set_long_done = false;
        s_set_ticks = 0U;
        s_up_held = false;
        s_down_held = false;
        s_down_moved = false;
        s_up_ticks = 0U;
        s_down_ticks = 0U;
        (void)bsp_key_pressed_event(APP_MENU_KEY_SET);
        (void)bsp_key_pressed_event(APP_MENU_KEY_UP);
        (void)bsp_key_pressed_event(APP_MENU_KEY_DOWN);
        return;
    }

    set_press = bsp_key_pressed_event(APP_MENU_KEY_SET);
    up_press = bsp_key_pressed_event(APP_MENU_KEY_UP);
    down_press = bsp_key_pressed_event(APP_MENU_KEY_DOWN);

    if (up_press)
    {
        s_up_held = true;
        s_up_ticks = 0U;
        menu_up_action(1);
    }

    if (down_press)
    {
        const menu_item_def_t *item = menu_current_item();

        s_down_held = true;
        s_down_ticks = 0U;
        /* PIN/无符号数值编辑：短按=移位，按下即执行；若按住到长按阈值，
         * 触发减一前先回退这次移位，保持“长按减当前位”的语义。 */
        s_down_moved = ((s_state == MENU_STATE_PIN) ||
                        ((s_state == MENU_STATE_EDIT) && (item != RT_NULL) &&
                         (item->kind == MENU_KIND_VALUE) && !s_edit_signed));

        menu_down_short();
    }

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
                menu_up_action(menu_repeat_step(s_up_ticks));
            }
        }
    }

    if (s_down_held)
    {
        if (!bsp_key_is_down(APP_MENU_KEY_DOWN))
        {
            s_down_held = false;
            s_down_moved = false;
        }
        else
        {
            s_down_ticks++;
            if ((s_down_ticks >= MENU_REPEAT_DELAY_TICKS) &&
                (((s_down_ticks - MENU_REPEAT_DELAY_TICKS) % MENU_REPEAT_PERIOD_TICKS) == 0U))
            {
                if (s_down_moved)
                {
                    menu_down_undo_move();
                    s_down_moved = false;
                }
                menu_down_long(menu_repeat_step(s_down_ticks));
            }
        }
    }

    if (set_press)
    {
        s_set_held = true;
        s_set_long_done = false;
        s_set_ticks = 0U;
    }

    if (s_set_held)
    {
        uint16_t long_ticks = (s_state == MENU_STATE_NORMAL) ? MENU_NORMAL_LONG_TICKS
                                                             : MENU_LONG_TICKS;

        if (!bsp_key_is_down(APP_MENU_KEY_SET))
        {
            s_set_held = false;
            if (!s_set_long_done)
            {
                menu_set_short();
            }
        }
        else
        {
            s_set_ticks++;
            if ((!s_set_long_done) && (s_set_ticks >= long_ticks))
            {
                s_set_long_done = true;
                menu_set_long();
            }
        }
    }
}

/*------------------------------------------状态推进------------------------------------------*/
static void menu_update_state(void)
{
    s_blink_ticks++;
    if (s_blink_ticks >= (MENU_BLINK_TICKS * 2U))
    {
        s_blink_ticks = 0U;
    }
    s_blink_hide = (s_blink_ticks >= MENU_BLINK_TICKS);

    if (s_state == MENU_STATE_FEEDBACK)
    {
        if (s_feedback_ticks > 0U)
        {
            s_feedback_ticks--;
            if (s_feedback_ticks == 0U)
            {
                if (s_feedback_return == MENU_STATE_NORMAL)
                {
                    menu_enter_normal();
                }
                else
                {
                    s_state = s_feedback_return;
                    s_state_ticks = 0U;
                }
            }
        }
        return;
    }

    /* 校正点采集等待 */
    if (s_state == MENU_STATE_CAL_POINT)
    {
        menu_cal_poll();
    }
#if DPS_USING_SENSOR_FIT
    if (s_state == MENU_STATE_TCAL_EDIT)
    {
        menu_tcal_poll();
    }
#endif

    /* 超时：标定页不参与 */
    if ((s_state == MENU_STATE_PIN) ||
        (s_state == MENU_STATE_BROWSE) ||
        (s_state == MENU_STATE_EDIT) ||
        (s_state == MENU_STATE_CHOICE))
    {
        uint16_t limit;

        s_state_ticks++;
        if ((s_state == MENU_STATE_PIN) ||
            ((s_state == MENU_STATE_CHOICE) && (s_choice_kind == MENU_CHOICE_PVZERO)))
        {
            limit = MENU_TIMEOUT_SHORT_TICKS;
        }
        else
        {
            limit = MENU_TIMEOUT_MENU_TICKS;
        }

        if (s_state_ticks >= limit)
        {
            rt_kprintf("menu: timeout\r\n");
            menu_enter_normal();
        }
    }
}

/*------------------------------------------页面模型------------------------------------------*/
static uint8_t menu_edit_cursor_left(void)
{
    uint8_t digits = 0U;
    uint32_t mag;
    uint8_t total;

    /* 与页面模型相同的数值格式：按十进制位数（至少小数位+1）计算，带负号时左移 1 位 */
    mag = (s_edit_value < 0) ? (uint32_t)(-(int64_t)s_edit_value) : (uint32_t)s_edit_value;

    do
    {
        digits++;
        mag /= 10U;
    } while (mag != 0U);

    if (digits <= (uint8_t)s_edit_decimals)
    {
        digits = (uint8_t)(s_edit_decimals + 1U);
    }

    total = digits;

    if (s_edit_cursor >= total)
    {
        return DISPLAY_CURSOR_NONE;
    }

    if (s_edit_value < 0)
    {
        return (uint8_t)(1U + (total - 1U - s_edit_cursor));
    }

    return (uint8_t)(total - 1U - s_edit_cursor);
}

static void menu_view_fill_item(app_menu_view_info_t *info, const menu_item_def_t *item, bool edit)
{
    uint8_t decimals = 0U;
    display_unit_t unit = DISPLAY_UNIT_NONE;

    info->prompt = menu_item_prompt(item);
    info->cursor_pos = DISPLAY_CURSOR_NONE;

    if (item->kind == MENU_KIND_ENUM)
    {
        uint8_t idx;

        if (edit)
        {
            idx = s_edit_enum_index;
        }
        else if (item->offset == MENU_OFFSET_TRANSIENT)
        {
            idx = s_restore_factory ? 1U : 0U;
        }
        else
        {
            int32_t *field = menu_item_field(item);
            idx = menu_enum_index_of(item->enum_id, (field != RT_NULL) ? *field : 0);
        }

        info->text = menu_enum_text(item->enum_id, idx);
        info->value = menu_enum_value(item->enum_id, idx);
    }
    else if (edit)
    {
        info->value = s_edit_value;
        info->decimals = s_edit_decimals;
        info->unit = s_edit_unit;
    }
    else if ((item->kind == MENU_KIND_END) || (item->kind == MENU_KIND_FIT) ||
             (item->kind == MENU_KIND_TCAL))
    {
        /* 动作项没有读写字段，浏览时只显示提示，不误显示零偏移字段 */
        info->text = "--";
        info->value = 0;
    }
    else
    {
        info->value = menu_item_display_value(item, &decimals, &unit);
        info->decimals = decimals;
        info->unit = unit;
    }

    menu_item_minmax(item, &info->min_value, &info->max_value);

    if (edit && (item->kind == MENU_KIND_VALUE))
    {
        info->decimals = s_edit_decimals;
        info->unit = s_edit_unit;
        if (s_edit_signed)
        {
            info->cursor_pos = DISPLAY_CURSOR_NONE;
        }
        else
        {
            info->cursor_pos = menu_edit_cursor_left();
        }
    }
}

static void menu_view_build(app_menu_view_info_t *info)
{
    memset(info, 0, sizeof(*info));
    info->cursor_pos = DISPLAY_CURSOR_NONE;
    info->value_valid = true;

    switch (s_state)
    {
    case MENU_STATE_NORMAL:
        info->view = APP_MENU_VIEW_NORMAL;
        break;

    case MENU_STATE_PIN:
        info->view = APP_MENU_VIEW_PIN;
        info->prompt = "PIN";
        info->value = s_pin_value;
        info->cursor_pos = s_pin_cursor;
        info->blink_hide = s_blink_hide;
        break;

    case MENU_STATE_BROWSE:
    {
        const menu_item_def_t *item = menu_current_item();
        info->view = APP_MENU_VIEW_ITEM;
        if (item != RT_NULL)
        {
            menu_view_fill_item(info, item, false);
        }
        break;
    }

    case MENU_STATE_EDIT:
    {
        const menu_item_def_t *item = menu_current_item();
        info->view = APP_MENU_VIEW_EDIT;
        if (item != RT_NULL)
        {
            menu_view_fill_item(info, item, true);
            info->blink_hide = s_blink_hide;
        }
        break;
    }

    case MENU_STATE_CHOICE:
        info->view = APP_MENU_VIEW_CHOICE;
        info->prompt = (s_choice_kind == MENU_CHOICE_END) ? "End" : "P=0";
        info->text = (s_choice_kind == MENU_CHOICE_END)
                         ? s_end_text[(s_choice_index < 2U) ? s_choice_index : 0U]
                         : s_pvzero_text[(s_choice_index < 3U) ? s_choice_index : 0U];
        break;

    case MENU_STATE_CAL_POINT:
    {
        bool show_raw = menu_cal_show_raw();
        int32_t unit_code;
        int32_t dot;
        uint8_t decimals;
        display_unit_t unit;

        info->view = APP_MENU_VIEW_CAL_POINT;
        info->index = (uint8_t)(s_cal_index + 1U);
        info->total = (uint8_t)s_work.cal_point_count;

        menu_current_unit(2U, &unit_code, &dot);

        if (show_raw)
        {
            info->prompt = "A/D";
            info->value = s_cal_raw;
            info->decimals = 0U;
            info->unit = DISPLAY_UNIT_NONE;
            info->waiting = (s_cal_phase == 1U);
            if (s_cal_phase == 1U)
            {
                /* 采集中：提示符 A/D 闪烁（不是主值闪烁） */
                info->blink_hide = s_blink_hide;
                info->prompt_blink = s_blink_hide;
            }
        }
        else
        {
            /* 压力显示阶段：提示符显示工厂单位短码 */
            info->prompt = app_menu_view_unit_prompt(unit_code);
            info->value = s_edit_value;
            decimals = (uint8_t)dot;
            info->decimals = decimals;
            unit = app_menu_view_unit_from_code(unit_code);
            info->unit = unit;
            if (menu_cal_point_editable(s_cal_index))
            {
                info->cursor_pos = DISPLAY_CURSOR_NONE;
            }
        }
        break;
    }

#if DPS_USING_SENSOR_FIT
    case MENU_STATE_FIT_EDIT:
        if (s_fit_phase == MENU_FIT_COUNT)
        {
            info->view = APP_MENU_VIEW_COUNT;
            info->number = 97U;
            info->name = "FIT POINTS";
            info->value = s_fit_count;
            info->min_value = APP_MENU_FIT_POINTS_MIN;
            info->max_value = APP_MENU_FIT_POINTS_MAX;
        }
        else
        {
            info->view = APP_MENU_VIEW_FIT_POINT;
            info->number = 97U;
            info->index = (uint8_t)(s_fit_index + 1U);
            info->total = s_fit_count;
            info->value = s_edit_value;
            info->decimals = 2U;
            info->unit = DISPLAY_UNIT_MPA;
            info->waiting = false;
        }
        break;

    case MENU_STATE_TCAL_EDIT:
        if (s_tcal_phase == MENU_TCAL_COUNT_M)
        {
            info->view = APP_MENU_VIEW_COUNT;
            info->number = 96U;
            info->name = "FIT POINTS";
            info->value = s_tcal_m;
            info->min_value = APP_MENU_FIT_POINTS_MIN;
            info->max_value = APP_MENU_FIT_POINTS_MAX;
        }
        else if (s_tcal_phase == MENU_TCAL_COUNT_N)
        {
            info->view = APP_MENU_VIEW_COUNT;
            info->number = 96U;
            info->name = "TEMP POINTS";
            info->value = s_tcal_n;
            info->min_value = APP_MENU_TCAL_N_MIN;
            info->max_value = APP_MENU_TCAL_N_MAX;
        }
        else if ((s_tcal_phase == MENU_TCAL_TEMP) || (s_tcal_phase == MENU_TCAL_TEMP_WAIT))
        {
            int32_t t_01c = 0;
            info->view = APP_MENU_VIEW_TCAL_TEMP;
            info->number = 96U;
            info->index = (uint8_t)(s_tcal_ti + 1U);
            info->total = s_tcal_n;
            info->value_valid = sensor_get_temperature(&t_01c);
            info->value = t_01c;
            info->decimals = 1U;
            info->unit = DISPLAY_UNIT_C;
            info->waiting = (s_tcal_phase == MENU_TCAL_TEMP_WAIT);
        }
        else
        {
            info->view = APP_MENU_VIEW_TCAL_POINT;
            info->number = 96U;
            info->index = (uint8_t)(s_tcal_ti + 1U);
            info->point = (uint8_t)(s_tcal_pi + 1U);
            info->point_total = s_tcal_m;
            info->cells = (uint16_t)(s_tcal_m * s_tcal_n);
            info->filled = (uint16_t)(s_tcal_ti * s_tcal_m + s_tcal_pi);
            info->value = s_edit_value;
            info->decimals = 2U;
            info->unit = DISPLAY_UNIT_MPA;
            info->waiting = (s_tcal_phase == MENU_TCAL_POINT_WAIT);
        }
        break;
#endif

    case MENU_STATE_FEEDBACK:
        info->view = APP_MENU_VIEW_FEEDBACK;
        info->toast_ok = s_feedback_ok;
        info->toast_code = s_feedback_code;
        info->toast_detail = s_feedback_detail;
        break;

    default:
        info->view = APP_MENU_VIEW_NORMAL;
        break;
    }
}

static void menu_view_refresh(void)
{
    app_menu_view_info_t info;

    menu_view_build(&info);
    app_menu_view_show(&info);
}

static void menu_view_tick(void)
{
    rt_tick_t now = rt_tick_get();
    rt_tick_t period = 100U;

    if (s_state == MENU_STATE_NORMAL)
    {
        period = app_measure_alarm_active() ? 100U : 500U; /* 超量程闪烁时加快刷新，避免与 500 ms 相位同步 */
    }

    if (!s_view_dirty &&
        ((rt_tick_t)(now - s_view_last_tick) < rt_tick_from_millisecond((rt_int32_t)period)))
    {
        return;
    }

    s_view_dirty = false;
    s_view_last_tick = now;
    menu_view_refresh();
}

/*------------------------------------------服务接口------------------------------------------*/
void app_menu_service(void)
{
    /* 首次调用在菜单线程完成页面初始化，避免 main 线程承担显示调用链。 */
    if (!s_service_started)
    {
        s_service_started = true;
#if DPS_USING_SENSOR_FIT
        menu_log_model();
#endif
        menu_view_refresh();
        s_view_last_tick = rt_tick_get();
    }

    bsp_key_scan();
    display_service();
    menu_process_keys();
    menu_update_state();
#if DPS_USING_SENSOR_FIT
    (void)app_cal_service();
#endif
#if DPS_USING_LOG && DPS_USING_RTT
    app_log_service();
#endif
    menu_view_tick();
}

void app_menu_init(void)
{
    s_state = MENU_STATE_NORMAL;
    s_state_ticks = 0U;
    s_blink_ticks = 0U;
    s_visible_count = 0U;
    s_item_index = 0U;
    s_work_active = false;
    s_restore_factory = false;
    s_service_started = false;
    s_view_last_tick = 0U;
    s_view_dirty = false;
}
