/************************************************************************************************/
/**
* @file               display.c
* @author             2088 Project
* @brief              显示服务抽象层实现：绑定后端 ops，提供与具体屏无关的绘制/格式化接口。
*
*                     所有函数在未初始化或后端未实现对应操作时安全返回；应用不需要判断
*                     当前是段码屏还是图形屏。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include "display.h"

/*-------------------------------------------variables------------------------------------------*/
/* 当前绑定的显示后端；display_init 成功后才非空 */
static const display_ops_t *s_display_ops = RT_NULL;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  绑定显示后端并初始化
* @param  ops 后端操作表
* @retval RT_EOK 成功；-RT_EINVAL 参数错误；其它为后端 init 的返回值
*/
rt_err_t display_init(const display_ops_t *ops)
{
    rt_err_t err;

    if ((ops == RT_NULL) || (ops->init == RT_NULL))
    {
        return -RT_EINVAL;
    }

    err = ops->init();
    if (err != RT_EOK)
    {
        return err;
    }

    s_display_ops = ops;
    return RT_EOK;
}

/**
* @brief  当前后端名称
* @retval 未初始化时返回 "none"
*/
const char *display_name(void)
{
    return (s_display_ops != RT_NULL) ? s_display_ops->name : "none";
}

/**
* @brief  当前后端可用的逻辑字符位数
* @retval 未初始化时返回 0
*/
uint8_t display_digit_count(void)
{
    return (s_display_ops != RT_NULL) ? s_display_ops->digit_count : 0U;
}

/**
* @brief  清空显示缓冲
* @retval 无
*/
void display_clear(void)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->clear != RT_NULL))
    {
        s_display_ops->clear();
    }
}

/**
* @brief  把显示缓冲写到屏上
* @retval 无
*/
void display_flush(void)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->flush != RT_NULL))
    {
        s_display_ops->flush();
    }
}

/**
* @brief  在指定位置显示一个字符
* @param  pos 逻辑字符位（0 起）
* @param  ch  字符
* @retval 无
*/
void display_show_char(uint8_t pos, char ch)
{
    if ((s_display_ops == RT_NULL) || (s_display_ops->show_char == RT_NULL) ||
        (pos >= s_display_ops->digit_count))
    {
        return;
    }

    s_display_ops->show_char(pos, ch);
}

/**
* @brief  从 first_pos 起连续显示一个字符串
* @param  first_pos 起始逻辑字符位
* @param  text      以 '\0' 结尾的字符串
* @retval 无
*/
void display_show_text(uint8_t first_pos, const char *text)
{
    uint8_t pos = first_pos;

    if ((s_display_ops == RT_NULL) || (text == RT_NULL))
    {
        return;
    }

    while ((*text != '\0') && (pos < s_display_ops->digit_count))
    {
        display_show_char(pos, *text);
        pos++;
        text++;
    }
}

/**
* @brief  在连续若干位上右对齐显示无符号十进制数（前导零消隐）
* @param  first_pos 起始逻辑字符位
* @param  digits    占用位数
* @param  value     数值
* @retval RT_EOK 成功；-RT_EINVAL 参数越界/数值放不下/未初始化
*/
rt_err_t display_show_uint(uint8_t first_pos, uint8_t digits, uint32_t value)
{
    char text[DISPLAY_MAX_DIGITS + 1U];
    uint32_t limit = 1U;
    uint8_t i;

    if ((s_display_ops == RT_NULL) || (digits == 0U) || (digits > DISPLAY_MAX_DIGITS) ||
        (first_pos >= s_display_ops->digit_count) ||
        ((uint16_t)first_pos + (uint16_t)digits > (uint16_t)s_display_ops->digit_count))
    {
        return -RT_EINVAL;
    }

    for (i = 0U; i < digits; i++)
    {
        limit *= 10U;
    }

    if (value >= limit)
    {
        return -RT_EINVAL;
    }

    /* 从右向左填数字 */
    for (i = 0U; i < digits; i++)
    {
        text[digits - 1U - i] = (char)('0' + (value % 10U));
        value /= 10U;
    }

    /* 前导零消隐，但保留最低位的一个 0 */
    for (i = 0U; (i + 1U) < digits; i++)
    {
        if (text[i] != '0')
        {
            break;
        }
        text[i] = ' ';
    }
    text[digits] = '\0';

    display_show_text(first_pos, text);
    return RT_EOK;
}

/**
* @brief  设置/清除某一位后面的小数/负号点
* @param  pos 逻辑字符位
* @param  on  true=点亮
* @retval 无
*/
void display_set_decimal_point(uint8_t pos, bool on)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->set_decimal_point != RT_NULL))
    {
        s_display_ops->set_decimal_point(pos, on);
    }
}

/**
* @brief  选择单位
* @param  unit 单位
* @retval 无
*/
void display_set_unit(display_unit_t unit)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->set_unit != RT_NULL))
    {
        s_display_ops->set_unit(unit);
    }
}

/**
* @brief  开关一个状态图标
* @param  icon 图标编号
* @param  on   true=点亮
* @retval 无
*/
void display_set_icon(display_icon_t icon, bool on)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->set_icon != RT_NULL))
    {
        s_display_ops->set_icon(icon, on);
    }
}

/**
* @brief  设置弧形刻度
* @param  permille 千分比 0~1000
* @retval 无
*/
void display_set_scale(uint16_t permille)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->set_scale != RT_NULL))
    {
        s_display_ops->set_scale(permille);
    }
}

/**
* @brief  开关背光
* @param  on true=点亮
* @retval 无
*/
void display_set_backlight(bool on)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->set_backlight != RT_NULL))
    {
        s_display_ops->set_backlight(on);
    }
}

/**
* @brief  掉电紧急关闭显示输出
* @retval 无
*/
void display_power_off(void)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->power_off != RT_NULL))
    {
        s_display_ops->power_off();
    }
}

/**
* @brief  供电恢复后恢复显示输出
* @retval 无
*/
void display_power_on(void)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->power_on != RT_NULL))
    {
        s_display_ops->power_on();
    }
}

/**
* @brief  显示周期服务
* @retval 无
*/
void display_service(void)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->service != RT_NULL))
    {
        s_display_ops->service();
    }
}

/**
* @brief  显示一屏完整界面（菜单/测量）
* @param  screen 界面内容
* @retval 无
* @note   后端内部负责刷屏；后端未实现 show_screen 时为空操作。
*/
void display_screen_show(const display_screen_t *screen)
{
    if ((s_display_ops != RT_NULL) && (s_display_ops->show_screen != RT_NULL) &&
        (screen != RT_NULL))
    {
        s_display_ops->show_screen(screen);
    }
}

/**
* @brief  通用上板自检图
* @retval 无
*/
void display_test_pattern(void)
{
    uint8_t i;
    uint8_t count;

    if (s_display_ops == RT_NULL)
    {
        return;
    }

    count = s_display_ops->digit_count;
    if (count > DISPLAY_MAX_DIGITS)
    {
        count = DISPLAY_MAX_DIGITS;
    }

    display_clear();

    for (i = 0U; i < count; i++)
    {
        display_show_char(i, (char)('1' + (i % 9U)));
    }

    for (i = 0U; i < (uint8_t)DISPLAY_ICON_NUM; i++)
    {
        display_set_icon((display_icon_t)i, true);
    }

    display_set_unit(DISPLAY_UNIT_MPA);
    display_set_scale(500U);
    display_flush();
}
