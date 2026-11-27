/************************************************************************************************/
/**
* @file               display.h
* @author             2088 Project
* @brief              显示服务抽象层：应用只依赖本文件，不直接访问具体屏或控制器。
*
*                     分层结构：
*                       display.c/h                 本层：统一 API、后端 ops 表、数字/文本格式化
*                         ├─ display_lcm59020.c/h   第一版：LCM59020 段码 LCD（HT1620 三线）
*                         │    └─ ht1620.c/h        HT1620 控制器位操作（可独立复用）
*                         └─ display_st7567.c/h     第二版：ZKYD-COG12864B-035 128×64 图形 LCD
*                                                   （ST7567 4-SPI + u8g2，_1 页缓冲）
*
*                     换屏时只新增/替换 backend，并在 rtconfig.h 的 DPS_DISPLAY_* 中选择；
*                     应用、菜单、报警等上层代码只调用 display_*，不随屏变化改动。
*                     ops 表中未实现的函数指针可以为 RT_NULL，本层会安全跳过。
*
* @attention
* 显示层不做互斥：约定只有一个写者（菜单/界面线程）调用 display_*；其它线程只读业务状态。
* 逻辑字符位固定为 8（DISPLAY_MAX_DIGITS），与当前段码屏一致；图形屏后端可以把这 8 位
* 映射到自己的版面。需要更多字段时同时评估两个后端，避免把某一块屏的布局泄漏到上层。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef DISPLAY_H
#define DISPLAY_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <rtthread.h>
#include "rtconfig.h"

/*-------------------------------------------defines--------------------------------------------*/
#define DISPLAY_MAX_DIGITS              (8U)        /* 逻辑字符位上限 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  单位（同一时刻只显示一种；DISPLAY_UNIT_NONE 关闭所有单位）
* @note   段码屏没有 "t"（吨）图标，DPS 的 LCM59020 后端会忽略 DISPLAY_UNIT_T。
*/
typedef enum
{
    DISPLAY_UNIT_NONE = 0,
    DISPLAY_UNIT_MPA,               /* MPa */
    DISPLAY_UNIT_T,                 /* t（吨） */
    DISPLAY_UNIT_C,                 /* ℃ */
    DISPLAY_UNIT_KPA,               /* kPa */
    DISPLAY_UNIT_MA,                /* mA */
    DISPLAY_UNIT_PERCENT,           /* % */
    DISPLAY_UNIT_KGF_CM2,           /* kgf/cm² */
    DISPLAY_UNIT_MMH2O,             /* mmH2O */
    DISPLAY_UNIT_PSI,               /* psi */
    DISPLAY_UNIT_BAR,               /* bar */
    DISPLAY_UNIT_MMHG,              /* mmHg */
    DISPLAY_UNIT_NUM
} display_unit_t;

/**
* @brief  状态图标（各自独立开关）
*/
typedef enum
{
    DISPLAY_ICON_ALARM = 0,         /* 警示三角 */
    DISPLAY_ICON_CLOCK,             /* 时钟/秒表 */
    DISPLAY_ICON_BATTERY,           /* 电池外框 */
    DISPLAY_ICON_BATTERY_1,         /* 电量格 1 */
    DISPLAY_ICON_BATTERY_2,         /* 电量格 2 */
    DISPLAY_ICON_BATTERY_3,         /* 电量格 3 */
    DISPLAY_ICON_TRIANGLE_UP,       /* 上三角 */
    DISPLAY_ICON_TRIANGLE_MID,      /* 中三角 */
    DISPLAY_ICON_TRIANGLE_DOWN,     /* 下三角 */
    DISPLAY_ICON_NUM
} display_icon_t;

/**
* @brief  显示后端操作表
* @note   函数指针允许为 RT_NULL；digit_count 为本后端能显示的逻辑字符位数。
*         init 成功返回 RT_EOK，失败返回负错误码（如 -RT_ENOSYS 表示尚未实现）。
*/
typedef struct display_ops
{
    const char *name;                               /**< 后端名称，用于日志 */
    uint8_t     digit_count;                        /**< 逻辑字符位数（LCM59020 为 8） */

    rt_err_t (*init)(void);                         /**< 初始化硬件并清屏 */
    void     (*clear)(void);                        /**< 清空显示缓冲（不刷屏） */
    void     (*flush)(void);                        /**< 把缓冲写到屏上 */
    void     (*show_char)(uint8_t pos, char ch);    /**< 在 pos 位显示一个字符 */
    void     (*set_decimal_point)(uint8_t pos, bool on); /**< pos 位后的小数/负号点 */
    void     (*set_unit)(display_unit_t unit);      /**< 选择单位 */
    void     (*set_icon)(display_icon_t icon, bool on);  /**< 开关状态图标 */
    void     (*set_scale)(uint16_t permille);       /**< 弧形刻度，0~1000 */
    void     (*set_backlight)(bool on);             /**< 背光（未接线时可为空实现） */
} display_ops_t;

/*-------------------------------------------variables------------------------------------------*/
#if DPS_DISPLAY_LCM59020
/** 第一版：LCM59020 段码屏 */
extern const display_ops_t display_lcm59020_ops;
#endif
#if DPS_DISPLAY_ST7567
/** 第二版：ZKYD-COG12864B-035 / ST7567 图形屏（u8g2） */
extern const display_ops_t display_st7567_ops;
#endif

/* 编译期选择：必须且只能选一种，避免两套后端同时初始化 */
#if ((DPS_DISPLAY_LCM59020 + DPS_DISPLAY_ST7567) != 1)
#error "Select exactly one display backend (DPS_DISPLAY_LCM59020 / DPS_DISPLAY_ST7567)"
#endif

#if DPS_DISPLAY_LCM59020
#define DISPLAY_DEFAULT_OPS             (&display_lcm59020_ops)
#else
#define DISPLAY_DEFAULT_OPS             (&display_st7567_ops)
#endif

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  绑定显示后端并初始化
* @param  ops 后端操作表（通常传 DISPLAY_DEFAULT_OPS）
* @retval RT_EOK 成功；-RT_EINVAL 参数错误；其它为后端 init 的返回值
* @note   必须在调度器启动后调用（段码后端内部用 rt_thread_mdelay 满足 tRSTD）。
*         初始化失败时不绑定后端，后续 display_* 调用全部为空操作。
*/
rt_err_t display_init(const display_ops_t *ops);

/**
* @brief  当前后端名称
* @retval 未初始化时返回 "none"
*/
const char *display_name(void);

/**
* @brief  当前后端可用的逻辑字符位数
* @retval 未初始化时返回 0
*/
uint8_t display_digit_count(void);

/**
* @brief  清空显示缓冲（需再调用 display_flush() 才看到变化）
*/
void display_clear(void);

/**
* @brief  把显示缓冲写到屏上
*/
void display_flush(void);

/**
* @brief  在指定位置显示一个字符
* @param  pos 逻辑字符位（0 起）
* @param  ch  字符；各后端支持范围见其头文件，未知字符按空格处理
*/
void display_show_char(uint8_t pos, char ch);

/**
* @brief  从 first_pos 起连续显示一个字符串（遇 '\0' 或到达末尾停止）
* @param  first_pos 起始逻辑字符位
* @param  text      以 '\0' 结尾的字符串
*/
void display_show_text(uint8_t first_pos, const char *text);

/**
* @brief  在连续若干位上右对齐显示无符号十进制数（前导零消隐）
* @param  first_pos 起始逻辑字符位
* @param  digits    占用位数 1~DISPLAY_MAX_DIGITS
* @param  value     数值，必须 < 10^digits
* @retval RT_EOK 成功；-RT_EINVAL 参数越界/数值放不下/未初始化
*/
rt_err_t display_show_uint(uint8_t first_pos, uint8_t digits, uint32_t value);

/**
* @brief  设置/清除某一位后面的小数/负号点
* @param  pos 逻辑字符位（段码屏只有 D1~D4 有独立点位，其它位置忽略）
* @param  on  true=点亮
*/
void display_set_decimal_point(uint8_t pos, bool on);

/**
* @brief  选择单位（同一时刻只显示一种；NONE 关闭）
* @param  unit 单位
*/
void display_set_unit(display_unit_t unit);

/**
* @brief  开关一个状态图标
* @param  icon 图标编号
* @param  on   true=点亮
*/
void display_set_icon(display_icon_t icon, bool on);

/**
* @brief  设置弧形刻度（0~1000，超出按端点处理）
* @param  permille 千分比
* @note   段码屏后端按单指针刻度处理（点亮 X1~X21 中的一个）；图形屏后端可画进度条。
*/
void display_set_scale(uint16_t permille);

/**
* @brief  开关背光（后端未接线时为空操作）
* @param  on true=点亮
*/
void display_set_backlight(bool on);

/**
* @brief  通用上板自检图：8 位显示 12345678，点亮全部图标、MPa 单位和半量程刻度
* @note   只通过通用 API 绘制，用于验证 display→backend 的整条链路。
*/
void display_test_pattern(void);

#ifdef __cplusplus
}
#endif

#endif /* DISPLAY_H */
