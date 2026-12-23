/************************************************************************************************/
/**
* @file               app_menu_view.c
* @author             2088 Project
* @brief              菜单页面模型（菜单逻辑与屏幕驱动之间的中间层）：
*                     菜单状态 → display_screen_t → display_screen_show()。
*
*                     本模块与屏无关：数值格式化、单位映射、小数位、百分比/报警显示和
*                     提示文案只在这里做一次，两块屏的主值显示逻辑因此一致。
*                     不出现任何具体屏的排版，也不得出现 DPS_DISPLAY_* 条件编译。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <string.h>
#include "app_menu_view.h"
#include "param.h"
#include "sensor.h"
#include "app_measure.h"

/*-------------------------------------------defines--------------------------------------------*/
#define VIEW_TEXT_MAX                   (14U)
#define VIEW_ALARM_BLINK_MS             (500U)
#define VIEW_SHO_ALT_MS                 (3000U)

/*-------------------------------------------variables------------------------------------------*/
static char s_value[VIEW_TEXT_MAX];
static char s_min[VIEW_TEXT_MAX];
static char s_max[VIEW_TEXT_MAX];
static char s_meta[VIEW_TEXT_MAX];
static char s_status[VIEW_TEXT_MAX];
static char s_range[VIEW_TEXT_MAX];
static char s_toast_code[8];

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化一屏默认值
* @param  screen 输出
* @retval 无
*/
static void view_set_defaults(display_screen_t *screen)
{
    memset(screen, 0, sizeof(*screen));
    screen->kind = DISPLAY_SCREEN_NORMAL;
    screen->unit = DISPLAY_UNIT_NONE;
    screen->progress = DISPLAY_PROGRESS_NONE;
    screen->cursor_pos = DISPLAY_CURSOR_NONE;
}

/**
* @brief  整数按小数位格式化（如 1250,2 → "12.50"）
* @param  buf      输出缓冲（至少 VIEW_TEXT_MAX）
* @param  value    数值
* @param  decimals 小数位 0~4
* @retval 无
*/
static void view_format_value(char *buf, int32_t value, uint8_t decimals)
{
    char digits[12];
    uint8_t count = 0U;
    uint8_t i;
    bool negative = (value < 0);
    uint32_t magnitude = negative ? (uint32_t)(-(int64_t)value) : (uint32_t)value;

    if (decimals > PARAM_DECIMAL_MAX)
    {
        decimals = PARAM_DECIMAL_MAX;
    }

    do
    {
        digits[count++] = (char)('0' + (magnitude % 10U));
        magnitude /= 10U;
    } while ((magnitude != 0U) && (count < (uint8_t)(sizeof(digits) - 1U)));

    while ((count <= decimals) && (count < (uint8_t)(sizeof(digits) - 1U)))
    {
        digits[count++] = '0';
    }

    if (negative)
    {
        *buf++ = '-';
    }

    for (i = count; i > 0U; i--)
    {
        if ((decimals > 0U) && (i == decimals))
        {
            *buf++ = '.';
        }
        *buf++ = digits[i - 1U];
    }

    *buf = '\0';
}

/**
* @brief  5 位定宽数字（PIN 输入，前导 0 保留）
*/
static void view_format_pin(char *buf, uint32_t value)
{
    uint8_t i;

    for (i = 0U; i < 5U; i++)
    {
        buf[4U - i] = (char)('0' + (value % 10U));
        value /= 10U;
    }
    buf[5] = '\0';
}

/**
* @brief  格式化 a/b（进度/点数）
*/
static void view_format_pair(char *buf, uint8_t first, uint8_t second)
{
    uint8_t pos = 0U;

    if (first >= 10U)
    {
        buf[pos++] = (char)('0' + (first / 10U));
    }
    buf[pos++] = (char)('0' + (first % 10U));
    buf[pos++] = '/';
    if (second >= 10U)
    {
        buf[pos++] = (char)('0' + (second / 10U));
    }
    buf[pos++] = (char)('0' + (second % 10U));
    buf[pos] = '\0';
}

/**
* @brief  格式化温度点状态（"T1/3"）
*/
static void view_format_temp_status(char *buf, uint8_t index, uint8_t total)
{
    uint8_t pos = 0U;

    buf[pos++] = 'T';
    if (index >= 10U)
    {
        buf[pos++] = (char)('0' + (index / 10U));
    }
    buf[pos++] = (char)('0' + (index % 10U));
    buf[pos++] = '/';
    if (total >= 10U)
    {
        buf[pos++] = (char)('0' + (total / 10U));
    }
    buf[pos++] = (char)('0' + (total % 10U));
    buf[pos] = '\0';
}

/**
* @brief  格式化温度补偿压力点状态（"T1 P2/5"）
*/
static void view_format_tcal_status(char *buf, uint8_t ti, uint8_t pi, uint8_t ptotal)
{
    uint8_t pos = 0U;

    buf[pos++] = 'T';
    if (ti >= 10U)
    {
        buf[pos++] = (char)('0' + (ti / 10U));
    }
    buf[pos++] = (char)('0' + (ti % 10U));
    buf[pos++] = ' ';
    buf[pos++] = 'P';
    if (pi >= 10U)
    {
        buf[pos++] = (char)('0' + (pi / 10U));
    }
    buf[pos++] = (char)('0' + (pi % 10U));
    buf[pos++] = '/';
    if (ptotal >= 10U)
    {
        buf[pos++] = (char)('0' + (ptotal / 10U));
    }
    buf[pos++] = (char)('0' + (ptotal % 10U));
    buf[pos] = '\0';
}

/**
* @brief  格式化范围（如 "3 - 8"）
*/
static void view_format_range(char *buf, int32_t min_value, int32_t max_value)
{
    char tmp[12];

    view_format_value(buf, min_value, 0U);
    strcat(buf, " - ");
    view_format_value(tmp, max_value, 0U);
    strcat(buf, tmp);
}

/**
* @brief  格式化温度信息行（"T 26.4~C"）
*/
static void view_format_temperature(char *buf, bool valid, int32_t t_01c)
{
    char *end;

    if (!valid)
    {
        strcpy(buf, "T --");
        return;
    }

    buf[0] = 'T';
    buf[1] = ' ';
    view_format_value(&buf[2], t_01c, 1U);

    end = buf;
    while (*end != '\0')
    {
        end++;
    }
    end[0] = '~';
    end[1] = 'C';
    end[2] = '\0';
}

/**
* @brief  失败码文本（"E-4"）
*/
static void view_format_error(char *buf, int8_t code)
{
    if (code < 0)
    {
        code = (int8_t)(-code);
    }
    if (code > 9)
    {
        code = 9;
    }

    buf[0] = 'E';
    buf[1] = '-';
    buf[2] = (char)('0' + code);
    buf[3] = '\0';
}

/**
* @brief  Unt 单位代码 → 显示层单位
* @param  code PARAM_UNIT_*（越界回落到 MPa）
* @retval display_unit_t
*/
static display_unit_t view_unit_from_code(int32_t code)
{
    switch (code)
    {
    case PARAM_UNIT_KPA:    return DISPLAY_UNIT_KPA;
    case PARAM_UNIT_PA:     return DISPLAY_UNIT_PA;
    case PARAM_UNIT_BAR:    return DISPLAY_UNIT_BAR;
    case PARAM_UNIT_MBAR:   return DISPLAY_UNIT_MBAR;
    case PARAM_UNIT_PSI:    return DISPLAY_UNIT_PSI;
    case PARAM_UNIT_MH2O:   return DISPLAY_UNIT_MH2O;
    case PARAM_UNIT_MMH2O:  return DISPLAY_UNIT_MMH2O;
    case PARAM_UNIT_KGF_CM2:return DISPLAY_UNIT_KGF_CM2;
    case PARAM_UNIT_M:      return DISPLAY_UNIT_M;
    case PARAM_UNIT_MM:     return DISPLAY_UNIT_MM;

    case PARAM_UNIT_MPA:
    default:
        return DISPLAY_UNIT_MPA;
    }
}

/**
* @brief  该单位在段码玻璃上是否有图标
*/
static bool view_unit_has_icon(display_unit_t unit)
{
    switch (unit)
    {
    case DISPLAY_UNIT_MPA:
    case DISPLAY_UNIT_KPA:
    case DISPLAY_UNIT_BAR:
    case DISPLAY_UNIT_PSI:
    case DISPLAY_UNIT_MMH2O:
    case DISPLAY_UNIT_KGF_CM2:
    case DISPLAY_UNIT_MMHG:
    case DISPLAY_UNIT_C:
    case DISPLAY_UNIT_MA:
    case DISPLAY_UNIT_PERCENT:
        return true;

    default:
        return false;
    }
}

/**
* @brief  没有玻璃图标的单位短代码（3 字符提示区显示）
*/
static const char *view_unit_short_code(display_unit_t unit)
{
    switch (unit)
    {
    case DISPLAY_UNIT_PA:   return "PA";
    case DISPLAY_UNIT_MBAR: return "MB";
    case DISPLAY_UNIT_MH2O: return "MH";
    case DISPLAY_UNIT_M:    return "M";
    case DISPLAY_UNIT_MM:   return "MM";

    default:
        return RT_NULL;
    }
}

/**
* @brief  压力单位代码 → 显示层单位（供菜单状态机使用）
* @param  unit_code PARAM_UNIT_* 代码（越界回落到 MPa）
* @retval display_unit_t
*/
display_unit_t app_menu_view_unit_from_code(int32_t unit_code)
{
    return view_unit_from_code(unit_code);
}

/**
* @brief  正常测量页：主值 + 单位 + 温度 + 刻度；SHO/报警在这里体现
*/
static void view_show_normal(display_screen_t *screen)
{
    dps_param_t *param = param_get();
    app_measure_t measure;
    int32_t t_01c = 0;
    bool temp_valid = sensor_get_temperature(&t_01c);
    bool calibrated = sensor_calibration_valid(param);
    display_unit_t unit;
    bool show_percent = false;
    rt_tick_t now = rt_tick_get();

    app_measure_snapshot(&measure);

    unit = view_unit_from_code(param->user_unit);
    screen->kind = DISPLAY_SCREEN_NORMAL;
    screen->status_left = "PRESSURE";
    screen->unit = unit;
    screen->progress = 0U;

    if (param->display_sho == PARAM_SHO_PERCENT)
    {
        show_percent = true;
    }
    else if (param->display_sho == PARAM_SHO_ALTERNATE)
    {
        show_percent = ((now / rt_tick_from_millisecond(VIEW_SHO_ALT_MS)) & 1U) != 0U;
    }

    if (show_percent)
    {
        screen->unit = DISPLAY_UNIT_PERCENT;
    }

    if (!calibrated)
    {
        screen->status_left = "NOT CAL";
        screen->value = "----";
    }
    else if (!measure.valid)
    {
        screen->status_left = "NO SAMPLE";
        screen->value = "----";
    }
    else
    {
        if (show_percent)
        {
            view_format_value(s_value, measure.percent_permille, 1U);
            screen->value = s_value;
            screen->progress = (uint16_t)measure.percent_permille;
        }
        else
        {
            view_format_value(s_value, measure.value, measure.decimals);
            screen->value = s_value;
            if (param->range_out_high > param->range_out_low)
            {
                int64_t pct = ((int64_t)measure.pressure - param->range_out_low) * 1000;
                pct /= (param->range_out_high - param->range_out_low);
                if (pct < 0)
                {
                    pct = 0;
                }
                if (pct > 1000)
                {
                    pct = 1000;
                }
                screen->progress = (uint16_t)pct;
            }
            else
            {
                screen->progress = (uint16_t)(((uint32_t)(measure.pressure < 0 ? 0 : measure.pressure) *
                                               1000U) / SENSOR_PRESSURE_MAX);
            }
        }

        if (measure.alarm && (param->alarm_enable != 0))
        {
            screen->blink_hide = ((now / rt_tick_from_millisecond(VIEW_ALARM_BLINK_MS)) & 1U) != 0U;
        }
    }

    /* 提示区：有图标的单位显示 SHO 模式；无图标的单位显示单位短代码 */
    if (!show_percent && !view_unit_has_icon(unit))
    {
        screen->prompt = view_unit_short_code(unit);
    }
    else if (show_percent)
    {
        screen->prompt = "PCT";
    }
    else if (param->display_sho == PARAM_SHO_ALTERNATE)
    {
        screen->prompt = "AUT";
    }
    else
    {
        screen->prompt = "PV";
    }

    view_format_temperature(s_meta, temp_valid, t_01c);
    screen->meta_left = s_meta;
}

/**
* @brief  PIN 输入页：5 位数字 + prompt + 光标位
*/
static void view_show_pin(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_PIN;
    screen->prompt = (info->prompt != RT_NULL) ? info->prompt : "PIN";
    view_format_pin(s_value, (uint32_t)info->value);
    screen->value = s_value;
    screen->cursor_pos = info->cursor_pos;
    screen->blink_hide = info->blink_hide;
}

/**
* @brief  菜单项浏览页：prompt + 当前值
*/
static void view_show_item(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_ITEM;
    screen->prompt = info->prompt;
    screen->unit = info->unit;

    if (info->text != RT_NULL)
    {
        screen->value = info->text;
    }
    else
    {
        view_format_value(s_value, info->value, info->decimals);
        screen->value = s_value;
    }
}

/**
* @brief  编辑页：数值/枚举，带光标位和闪烁
*/
static void view_show_edit(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_EDIT;
    screen->prompt = info->prompt;
    screen->unit = info->unit;
    screen->cursor_pos = info->cursor_pos;
    screen->blink_hide = info->blink_hide;

    if (info->text != RT_NULL)
    {
        screen->value = info->text;
    }
    else
    {
        view_format_value(s_value, info->value, info->decimals);
        screen->value = s_value;
    }

    if (info->min_value != info->max_value)
    {
        view_format_value(s_min, info->min_value, info->decimals);
        view_format_value(s_max, info->max_value, info->decimals);
        screen->meta_left = s_min;
        screen->meta_right = s_max;

        if (info->max_value > info->min_value)
        {
            screen->progress = (uint16_t)(((int64_t)(info->value - info->min_value) * 1000) /
                                          (info->max_value - info->min_value));
        }
        else
        {
            screen->progress = 0U;
        }
    }
}

/**
* @brief  选择页：NO/YES/RESET、SAVE/NSAVE
*/
static void view_show_choice(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_CHOICE;
    screen->prompt = info->prompt;
    screen->value = info->text;
    screen->unit = DISPLAY_UNIT_NONE;
}

/**
* @brief  P96/P97 标定选点数页
*/
static void view_show_count(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_COUNT;
    screen->prompt = (info->number == 97U) ? "Ft " : "tC ";
    screen->status_left = (info->number == 97U) ? "FIT CAL" : "T-COMP";
    screen->status_right = (info->number == 97U) ? "P97" : "P96";
    screen->label = info->name;

    view_format_value(s_value, info->value, 0U);
    screen->value = s_value;

    view_format_range(s_range, info->min_value, info->max_value);
    screen->meta_left = s_range;
}

/**
* @brief  P97 拟合标定：逐点采样
*/
static void view_show_fit_point(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_POINT;
    screen->prompt = "F ";
    screen->status_left = "FIT CAL";
    view_format_pair(s_status, info->index, info->total);
    screen->status_right = s_status;
    screen->label = "APPLY PRESSURE";

    view_format_value(s_value, info->value, info->decimals);
    screen->value = s_value;
    screen->unit = info->unit;

    screen->dots_total = info->total;
    screen->dots_done = (uint8_t)(info->index - 1U);
    screen->dots_current = (uint8_t)(info->index - 1U);
    screen->progress = (uint16_t)(((uint32_t)info->value * 1000U) / (SENSOR_PRESSURE_MAX / 10));
}

/**
* @brief  P96 温度补偿：温度点
*/
static void view_show_tcal_temp(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_TEMP;
    screen->prompt = "tC ";
    screen->status_left = "T-COMP";
    view_format_temp_status(s_status, info->index, info->total);
    screen->status_right = s_status;
    screen->label = "STABILIZE TEMP";

    if (info->value_valid)
    {
        view_format_value(s_value, info->value, info->decimals);
        screen->value = s_value;
    }
    else
    {
        screen->value = "--";
    }
    screen->unit = info->unit;

    screen->dots_total = info->total;
    screen->dots_done = (uint8_t)(info->index - 1U);
    screen->dots_current = (uint8_t)(info->index - 1U);
}

/**
* @brief  P96 温度补偿：压力点
*/
static void view_show_tcal_point(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_POINT;
    screen->prompt = "t ";
    screen->status_left = "T-COMP";
    view_format_tcal_status(s_status, info->index, info->point, info->point_total);
    screen->status_right = s_status;
    screen->label = "APPLY PRESSURE";

    view_format_value(s_value, info->value, info->decimals);
    screen->value = s_value;
    screen->unit = info->unit;

    screen->cells_filled = info->filled;
    screen->cells_total = info->cells;

    if (info->cells > 0U)
    {
        screen->progress = (uint16_t)(((uint32_t)info->filled * 1000U) / info->cells);
    }
}

/**
* @brief  文档 AdL~AdH 校正点：压力值或 A/D 值
*/
static void view_show_cal_point(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_POINT;
    screen->prompt = info->prompt;
    screen->unit = info->unit;
    screen->cursor_pos = info->cursor_pos;
    screen->blink_hide = info->blink_hide;

    if (info->text != RT_NULL)
    {
        screen->value = info->text;
    }
    else
    {
        view_format_value(s_value, info->value, info->decimals);
        screen->value = s_value;
    }

    screen->dots_total = info->total;
    screen->dots_done = (info->index > 0U) ? (uint8_t)(info->index - 1U) : 0U;
    screen->dots_current = screen->dots_done;
}

/**
* @brief  操作结果提示
*/
static void view_show_feedback(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_CHOICE;
    screen->prompt = info->toast_ok ? "SAV" : "Err";

    if (info->toast_ok)
    {
        screen->value = "SAVED";
    }
    else
    {
        view_format_error(s_toast_code, info->toast_code);
        screen->value = s_toast_code;
    }
}

/**
* @brief  显示一屏菜单/测量界面
* @param  info 视图内容
* @retval 无
*/
void app_menu_view_show(const app_menu_view_info_t *info)
{
    display_screen_t screen;

    if (info == RT_NULL)
    {
        return;
    }

    view_set_defaults(&screen);
    screen.number = info->number;

    switch (info->view)
    {
    case APP_MENU_VIEW_NORMAL:
        view_show_normal(&screen);
        break;

    case APP_MENU_VIEW_PIN:
        view_show_pin(info, &screen);
        break;

    case APP_MENU_VIEW_ITEM:
        view_show_item(info, &screen);
        break;

    case APP_MENU_VIEW_EDIT:
        view_show_edit(info, &screen);
        break;

    case APP_MENU_VIEW_CHOICE:
        view_show_choice(info, &screen);
        break;

    case APP_MENU_VIEW_COUNT:
        view_show_count(info, &screen);
        break;

    case APP_MENU_VIEW_FIT_POINT:
        view_show_fit_point(info, &screen);
        break;

    case APP_MENU_VIEW_TCAL_TEMP:
        view_show_tcal_temp(info, &screen);
        break;

    case APP_MENU_VIEW_TCAL_POINT:
        view_show_tcal_point(info, &screen);
        break;

    case APP_MENU_VIEW_CAL_POINT:
        view_show_cal_point(info, &screen);
        break;

    case APP_MENU_VIEW_FEEDBACK:
        view_show_feedback(info, &screen);
        break;

    default:
        return;
    }

    display_screen_show(&screen);
}
