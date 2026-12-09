/************************************************************************************************/
/**
* @file               app_menu_view.c
* @author             2088 Project
* @brief              参数菜单的页面模型（菜单逻辑与屏幕驱动之间的中间层）：
*                     菜单状态 → display_screen_t → display_screen_show()。
*
*                     版面：正常测量、选号、数值编辑、枚举编辑、标定选点数、逐点采样、
*                     温度点、提示框。本模块与屏无关：数值格式化、单位映射、小数位、进度
*                     换算和提示文案只在这里做一次，两块屏的主值显示逻辑因此一致。
*                     不出现任何具体屏的排版（段码位数、7 段前缀、图标映射都在后端里），
*                     也不得出现 DPS_DISPLAY_* 条件编译或包含后端私有头文件。
*
*                     数值格式化为整数运算，不依赖 printf，避免菜单线程栈和代码体积膨胀。
*                     所有字符串缓冲都是静态的：本模块只在菜单线程调用，单写者约定。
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

/*-------------------------------------------variables------------------------------------------*/
static char s_value[VIEW_TEXT_MAX];
static char s_min[VIEW_TEXT_MAX];
static char s_max[VIEW_TEXT_MAX];
static char s_meta[VIEW_TEXT_MAX];
static char s_status[VIEW_TEXT_MAX];
static char s_range[VIEW_TEXT_MAX];
static char s_label[8];
static char s_toast_code[8];

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化一屏默认值（不画任何可选元素）
* @param  screen 输出
* @retval 无
*/
static void view_set_defaults(display_screen_t *screen)
{
    memset(screen, 0, sizeof(*screen));
    screen->kind = DISPLAY_SCREEN_NORMAL;
    screen->unit = DISPLAY_UNIT_NONE;
    screen->progress = DISPLAY_PROGRESS_NONE;
}

/**
* @brief  整数按小数位格式化（如 1250,2 → "12.50"）
* @param  buf      输出缓冲（至少 VIEW_TEXT_MAX）
* @param  value    数值
* @param  decimals 小数位 0~2
* @retval 无
*/
static void view_format_value(char *buf, int32_t value, uint8_t decimals)
{
    char digits[12];
    uint8_t count = 0U;
    uint8_t i;
    bool negative = (value < 0);
    uint32_t magnitude = negative ? (uint32_t)(-(int64_t)value) : (uint32_t)value;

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
* @brief  格式化 P 编号（如 8 → "P08"，96 → "P96"）
*/
static void view_format_p_number(char *buf, uint8_t number)
{
    buf[0] = 'P';
    buf[1] = (char)('0' + (number / 10U));
    buf[2] = (char)('0' + (number % 10U));
    buf[3] = '\0';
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
* @brief  P1 单位代码 → 显示层单位
* @param  code PARAM_UNIT_*（越界回落到 MPa）
* @retval display_unit_t
*/
static display_unit_t view_unit_from_code(int32_t code)
{
    switch (code)
    {
    case PARAM_UNIT_KPA:   return DISPLAY_UNIT_KPA;
    case PARAM_UNIT_MMH2O: return DISPLAY_UNIT_MMH2O;
    case PARAM_UNIT_PSI:   return DISPLAY_UNIT_PSI;

    case PARAM_UNIT_MPA:
    default:
        return DISPLAY_UNIT_MPA;
    }
}

/**
* @brief  压力单位代码 → 显示层单位（供菜单状态机使用）
* @param  unit_code P1 的 PARAM_UNIT_* 代码（越界回落到 MPa）
* @retval display_unit_t
*/
display_unit_t app_menu_view_unit_from_code(int32_t unit_code)
{
    return view_unit_from_code(unit_code);
}

/**
* @brief  命令项在选号页的页脚提示
*/
static const char *view_action_footer(uint8_t number)
{
    if (number == 8U)
    {
        return "SET=SAVE";
    }
    if (number == 98U)
    {
        return "SET=ZERO";
    }

    return "SET=CAL";
}

/**
* @brief  正常测量页：大数字 + 单位 + 温度 + 刻度
*/
static void view_show_normal(display_screen_t *screen)
{
    dps_param_t *param = param_get();
    app_measure_t measure;
    int32_t t_01c = 0;
    bool temp_valid = sensor_get_temperature(&t_01c);
    bool weight = (param->display_mode == 1);
    bool calibrated = sensor_calibration_valid(param);

    app_measure_snapshot(&measure);

    screen->kind = DISPLAY_SCREEN_NORMAL;
    screen->status_left = weight ? "LOAD" : "PRESSURE";
    screen->unit = weight ? DISPLAY_UNIT_T : view_unit_from_code(param->pressure_unit);
    screen->progress = 0U;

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
        view_format_value(s_value, measure.value, measure.decimals);
        screen->value = s_value;
        screen->progress = (uint16_t)(((uint32_t)measure.pressure * 1000U) / SENSOR_PRESSURE_MAX);
    }

    view_format_temperature(s_meta, temp_valid, t_01c);
    screen->meta_left = s_meta;
}

/**
* @brief  选号页：P 号大数字 + 参数名 + 当前值
*/
static void view_show_select(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_SELECT;
    screen->status_left = "MENU";

    view_format_p_number(s_label, info->number);
    screen->label = s_label;
    screen->sub_label = (info->name != RT_NULL) ? info->name : "UNDEFINED";

    if (info->action_item)
    {
        screen->footer_left = view_action_footer(info->number);
        screen->footer_right = "HOLD=EXIT";
        return;
    }

    if (info->name == RT_NULL)
    {
        screen->footer_left = "SET=----";
        screen->footer_right = "HOLD=EXIT";
        return;
    }

    if (info->enum_item)
    {
        screen->value = (info->value != 0) ? "LOAD" : "PRESS";
    }
    else
    {
        view_format_value(s_value, info->value, info->decimals);
        screen->value = s_value;
    }
    screen->unit = info->unit;
    if (info->number == 1U)
    {
        /* P1：选号页也跟着当前值点亮对应单位图标，方便确认已选单位 */
        screen->unit = view_unit_from_code(info->value);
    }
    screen->footer_left = "SET=EDIT";
    screen->footer_right = "HOLD=EXIT";
}

/**
* @brief  编辑页：数值编辑或 0/1 枚举编辑
*/
static void view_show_edit(const app_menu_view_info_t *info, display_screen_t *screen)
{
    view_format_p_number(s_status, info->number);
    screen->status_left = "EDIT";
    screen->status_right = s_status;
    screen->label = info->name;
    screen->footer_left = "SET=SAVE";
    screen->footer_right = "HOLD=ESC";

    screen->unit = info->unit;

    if (info->number == 1U)
    {
        /* P1：编辑时同步点亮当前选中的单位图标，数值仍是 0~3 的代码 */
        screen->unit = view_unit_from_code(info->value);
    }

    if (info->enum_item)
    {
        screen->kind = DISPLAY_SCREEN_ENUM;
        screen->value = (info->value != 0) ? "LOAD" : "PRESS";
        screen->option0 = "0 PRESS";
        screen->option1 = "1 LOAD";
        screen->option_active = (info->value != 0) ? 1U : 0U;
        return;
    }

    screen->kind = DISPLAY_SCREEN_EDIT;
    view_format_value(s_value, info->value, info->decimals);
    screen->value = s_value;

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

/**
* @brief  P96/P97 标定选点数页
*/
static void view_show_count(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_COUNT;
    screen->status_left = (info->number == 97U) ? "FIT CAL" : "T-COMP";
    view_format_p_number(s_status, info->number);
    screen->status_right = s_status;
    screen->label = info->name;

    view_format_value(s_value, info->value, 0U);
    screen->value = s_value;

    view_format_range(s_range, info->min_value, info->max_value);
    screen->meta_left = s_range;

    screen->footer_left = "SET=NEXT";
    screen->footer_right = "HOLD=EXIT";
}

/**
* @brief  P97 拟合标定：逐点采样
*/
static void view_show_fit_point(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_POINT;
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
    /* 标定页输入仍是 0.01 MPa，满量程按 SENSOR_PRESSURE_MAX/10 计 */
    screen->progress = (uint16_t)(((uint32_t)info->value * 1000U) / (SENSOR_PRESSURE_MAX / 10));

    screen->footer_left = info->waiting ? "SAMPLING..." : "SET=SAMPLE";
    screen->footer_right = "HOLD=EXIT";
}

/**
* @brief  P96 温度补偿：温度点
*/
static void view_show_tcal_temp(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_TEMP;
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

    screen->footer_left = info->waiting ? "WAITING..." : "SET=CAPTURE";
    screen->footer_right = "HOLD=EXIT";
}

/**
* @brief  P96 温度补偿：压力点
*/
static void view_show_tcal_point(const app_menu_view_info_t *info, display_screen_t *screen)
{
    screen->kind = DISPLAY_SCREEN_POINT;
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

    screen->footer_left = info->waiting ? "SAMPLING..." : "SET=SAMPLE";
    screen->footer_right = "HOLD=EXIT";
}

/**
* @brief  操作结果提示：选号页 + 提示框
*/
static void view_show_feedback(const app_menu_view_info_t *info, display_screen_t *screen)
{
    view_show_select(info, screen);

    screen->toast = true;
    screen->toast_ok = info->toast_ok;

    if (info->toast_ok)
    {
        screen->toast_title = "SAVED";
        screen->toast_detail = RT_NULL;
    }
    else
    {
        view_format_error(s_toast_code, info->toast_code);
        screen->toast_title = s_toast_code;
        screen->toast_detail = info->toast_detail;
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

    case APP_MENU_VIEW_SELECT:
        view_show_select(info, &screen);
        break;

    case APP_MENU_VIEW_EDIT:
        view_show_edit(info, &screen);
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

    case APP_MENU_VIEW_FEEDBACK:
        view_show_feedback(info, &screen);
        break;

    default:
        return;
    }

    display_screen_show(&screen);
}
