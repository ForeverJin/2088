/************************************************************************************************/
/**
* @file               display.h
* @author             2088 Project
* @brief              显示服务抽象层：应用只依赖本文件，不直接访问具体屏或控制器。
*
*                     分层结构（菜单逻辑与屏幕驱动之间的分工）：
*                       app_menu.c                 菜单状态机：只产出 app_menu_view_info_t
*                         └─ app_menu_view.c/h     页面模型（中间层）：菜单状态 → display_screen_t，
*                                                  │                      数值格式化/单位映射/进度换算
*                         │                        display_screen_show() 与屏无关
*                       display.c/h                 本层：统一 API、编译期选择唯一后端、ops 表
*                         └─ display_<panel>.c     每块屏一个后端，屏幕相关的排版只在这里：
*                              ├─ display_lcm59020.c   屏幕 A：LCM59020 段码 LCD（HT1620 四线）
*                              │     └─ ht1620.c        HT1620 控制器位操作（可独立复用）
*                              └─ display_st7567.c     屏幕 B：ST7567 128×64 点阵屏（u8g2，预留）
*
*                     后端由 rtconfig.h 的 DPS_DISPLAY_PANEL 条件编译选择（必须恰好一个）。
*                     硬性规则：app_menu.c、app_menu_view.c、display.c 中不得出现 DPS_DISPLAY_*
*                     条件编译，也不得包含后端私有头文件——换屏只改 rtconfig.h 和后端文件。
*                     ops 表中未实现的函数指针可以为 RT_NULL，本层会安全跳过。
*
*                     菜单/测量等整屏界面由 display_screen_show() 提交一个 display_screen_t：
*                     它是屏幕无关的页面模型。图形后端按 tools/ui_design/mockups 的 128×64
*                     版面绘制全部字段；段码后端显示能力有限，按 kind + number 自己生成
*                     短显示（主值、P 号、7 段前缀、E-n），不要求上层预先排版。
*
* @attention
* 显示层不做互斥：约定只有一个写者（菜单/界面线程）调用 display_*；其它线程只读业务状态。
* DISPLAY_MAX_DIGITS 是格式化缓冲的上限（8）；具体后端 digit_count 为实际可显示位数
* （LCM59020 的通用文本字段为 5，即 D1~D5，硬件 D6~D8 只走面板级接口；ST7567 为 8）。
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
* @note   顺序与文档 Unt 的 11 种单位一致；LCM59020 只为其中一部分单位提供图标，
*         没有图标的单位由页面模型在 prompt 字段给出短代码。
*/
typedef enum
{
    DISPLAY_UNIT_NONE = 0,
    DISPLAY_UNIT_MPA,               /* MPa */
    DISPLAY_UNIT_KPA,               /* kPa */
    DISPLAY_UNIT_PA,                /* Pa */
    DISPLAY_UNIT_BAR,               /* bar */
    DISPLAY_UNIT_MBAR,              /* mbar */
    DISPLAY_UNIT_PSI,               /* psi */
    DISPLAY_UNIT_MH2O,              /* mH2O */
    DISPLAY_UNIT_MMH2O,             /* mmH2O */
    DISPLAY_UNIT_KGF_CM2,           /* kgf/cm² */
    DISPLAY_UNIT_M,                 /* m */
    DISPLAY_UNIT_MM,                /* mm */
    DISPLAY_UNIT_C,                 /* ℃ */
    DISPLAY_UNIT_MA,                /* mA */
    DISPLAY_UNIT_PERCENT,           /* % */
    DISPLAY_UNIT_MMHG,              /* mmHg（面板图标，不在文档 11 单位菜单内） */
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
* @brief  整屏界面类型（display_screen_show 的版面选择）
* @note   版面定义见 tools/ui_design/render_mockups.py；图形后端按 128×64 版面绘制，
*         段码后端按 kind + number 生成短显示（见各后端的 show_screen）。
*/
typedef enum
{
    DISPLAY_SCREEN_NORMAL = 0,      /**< 正常测量：大数字 + 单位 + 温度/提示 + 刻度 */
    DISPLAY_SCREEN_SELECT,          /**< 菜单选号：P 号大数字 + 参数名 + 当前值 */
    DISPLAY_SCREEN_EDIT,            /**< 参数编辑：参数名 + 大数字 + min/max 标尺 */
    DISPLAY_SCREEN_ENUM,            /**< 枚举编辑：大号选项 + 两个选项胶囊 */
    DISPLAY_SCREEN_COUNT,           /**< 标定选点数：大数字 + 范围 */
    DISPLAY_SCREEN_POINT,           /**< 标定逐点：大数字 + 进度点或网格进度 */
    DISPLAY_SCREEN_TEMP,            /**< 温度点：大数字温度 + 进度点 */
    DISPLAY_SCREEN_PIN,             /**< 密码输入：5 位数字 + 当前位闪烁 */
    DISPLAY_SCREEN_ITEM,            /**< 菜单项浏览：3 字母提示 + 当前值 */
    DISPLAY_SCREEN_CHOICE,          /**< 二选一/三选一：提示 + 选项文本 */
    DISPLAY_SCREEN_NUM
} display_screen_kind_t;

/** progress 字段取该值时表示不画进度条/刻度 */
#define DISPLAY_PROGRESS_NONE           (0xFFFFU)
/** cursor_pos 取该值表示不闪烁某一位 */
#define DISPLAY_CURSOR_NONE             (0xFFU)

/**
* @brief  一屏完整界面（屏幕无关的页面模型）
* @note   所有字符串由调用方保证生命周期覆盖本次显示调用；可为 RT_NULL。
*         value 是唯一的主值文本（已格式化，可含 '.' / '-'），数值格式化、小数位与单位
*         映射只由页面模型（app_menu_view.c）做一次，两块屏的主值显示逻辑因此一致。
*         图形后端按 kind 选择版面并使用全部字段；显示能力有限的后端（段码）自行生成
*         短显示，不要求上层提供预排版结果。
*/
typedef struct
{
    display_screen_kind_t kind;     /**< 版面类型 */
    uint8_t     number;             /**< 本页对应的 P 编号 1~99（选号/编辑/标定页）；非参数页为 0 */

    const char *status_left;        /**< 状态栏左文本（如 "MENU" / "EDIT"） */
    const char *status_right;       /**< 状态栏右文本（如 "P05" / "2/5"） */
    bool        status_inverse;     /**< 状态栏反显（黑底白字） */

    const char *label;              /**< 主标签：SELECT 为 P 号（大号），其余为参数名/提示 */
    const char *sub_label;          /**< SELECT 的参数名（label 下方一行） */
    const char *value;              /**< 主值文本（已格式化，可含 '.' / '-'） */
    const char *prompt;             /**< 3 字符提示（文档菜单项/PIN/单位短码），可为 RT_NULL */
    uint8_t     cursor_pos;         /**< 闪烁位（从左起 0 起，DISPLAY_CURSOR_NONE=不闪） */
    bool        blink_hide;         /**< true=闪烁的隐藏相位（隐藏 cursor_pos 位、整个值或提示符） */
    bool        prompt_blink;       /**< true=blink_hide 相位隐藏提示符（AdL~AdH 采集时 A/D 闪烁） */
    display_unit_t unit;            /**< 主值单位 */

    const char *meta_left;          /**< 信息行左（如 "T 26.4~C"） */
    const char *meta_right;         /**< 信息行右 */
    const char *footer_left;        /**< 页脚左（按键提示） */
    const char *footer_right;       /**< 页脚右 */

    uint16_t    progress;           /**< 0~1000；DISPLAY_PROGRESS_NONE=不画 */
    uint8_t     dots_total;         /**< 进度点数；0=不画 */
    uint8_t     dots_done;          /**< 已完成点数 */
    uint8_t     dots_current;       /**< 当前点（0 起，空心+中心点） */
    uint16_t    cells_filled;       /**< 网格已采格数（cells_total>0 时画网格进度条） */
    uint16_t    cells_total;        /**< 网格总格数 */

    const char *option0;            /**< ENUM 选项 0 文本 */
    const char *option1;            /**< ENUM 选项 1 文本 */
    uint8_t     option_active;      /**< ENUM 当前选项（0/1） */

    bool        toast;              /**< 在版面上叠加操作结果提示框 */
    bool        toast_ok;           /**< true=成功（勾），false=失败（叉） */
    const char *toast_title;        /**< 提示标题（如 "SAVED" / "E-4"） */
    const char *toast_detail;       /**< 提示第二行（如 "FIT FAIL"） */
} display_screen_t;

/**
* @brief  显示后端操作表
* @note   函数指针允许为 RT_NULL；digit_count 为本后端能显示的逻辑字符位数。
*         init 成功返回 RT_EOK，失败返回负错误码（如 -RT_ENOSYS 表示尚未实现）。
*/
typedef struct display_ops
{
    const char *name;                               /**< 后端名称，用于日志 */
    uint8_t     digit_count;                        /**< 逻辑字符位数（LCM59020 通用字段为 5，ST7567 为 8） */

    rt_err_t (*init)(void);                         /**< 初始化硬件并清屏 */
    void     (*clear)(void);                        /**< 清空显示缓冲（不刷屏） */
    void     (*flush)(void);                        /**< 把缓冲写到屏上 */
    void     (*show_char)(uint8_t pos, char ch);    /**< 在 pos 位显示一个字符 */
    void     (*set_decimal_point)(uint8_t pos, bool on); /**< pos 位后的小数/负号点 */
    void     (*set_unit)(display_unit_t unit);      /**< 选择单位 */
    void     (*set_icon)(display_icon_t icon, bool on);  /**< 开关状态图标 */
    void     (*set_scale)(uint16_t permille);       /**< 弧形刻度，0~1000 */
    void     (*set_backlight)(bool on);             /**< 背光（未接线时可为空实现） */
    void     (*show_screen)(const display_screen_t *screen); /**< 整屏界面（内部刷屏） */
    void     (*power_off)(void);                    /**< 掉电紧急关闭输出（PVD 中断里调用，可为空） */
    void     (*power_on)(void);                     /**< 电压恢复后恢复显示（PVD 中断里调用，可为空） */
    void     (*service)(void);                      /**< 周期服务（延时开屏等非阻塞步骤，菜单线程调用，可为空） */
} display_ops_t;

/*-------------------------------------------variables------------------------------------------*/
/* 编译期选择唯一后端：由 rtconfig.h 的 DPS_DISPLAY_PANEL 推导（见 DPS_DISPLAY_LCM59020 /
 * DPS_DISPLAY_ST7567）。新增一块屏 = 新增一个 display_<panel>.c 并在这里加一个分支。 */
#if DPS_DISPLAY_LCM59020
/** 屏幕 A：LCM59020 段码屏（HT1620） */
extern const display_ops_t display_lcm59020_ops;
#define DISPLAY_DEFAULT_OPS             (&display_lcm59020_ops)
#elif DPS_DISPLAY_ST7567
/** 屏幕 B：ZKYD-COG12864B-035 128×64 图形屏（ST7567 + u8g2） */
extern const display_ops_t display_st7567_ops;
#define DISPLAY_DEFAULT_OPS             (&display_st7567_ops)
#else
#error "DPS_DISPLAY_PANEL must select exactly one display backend (0 = LCM59020, 1 = ST7567)"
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
* @param  pos 逻辑字符位（LCM59020 段码屏只有 D1~D4 有独立点位，其它位置忽略）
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
* @brief  掉电紧急关闭显示输出（关 LCD 偏压/背光）
* @note   在 PVD 欠压中断里调用，后端实现必须不依赖线程/阻塞接口。
*         后端未实现时为空操作。
*/
void display_power_off(void);

/**
* @brief  供电恢复后恢复显示输出（重写显存并重新打开 LCD 偏压/背光）
* @note   在 PVD 恢复中断里调用，后端实现必须不依赖线程/阻塞接口。
*         后端未实现时为空操作。
*/
void display_power_on(void);

/**
* @brief  显示周期服务（非阻塞延时开屏等）
* @note   由菜单线程周期调用（10 ms）；后端未实现时为空操作。
*/
void display_service(void);

/**
* @brief  通用上板自检图：按后端 digit_count 显示 1..N，点亮全部图标、MPa 单位和半量程刻度
* @note   只通过通用 API 绘制，用于验证 display→backend 的整条链路。
*/
void display_test_pattern(void);

/**
* @brief  显示一屏完整界面（菜单/测量）
* @param  screen 界面内容；RT_NULL 时忽略
* @note   后端内部完成刷屏，调用后不需要再调用 display_flush()。
*         图形后端按 mockups 的 128×64 版面绘制；段码后端按 kind + number 从同一份页面模型
*         生成 5 位短显示（主值/P 号/7 段前缀/E-n）、单位图标和刻度。
*         未初始化或后端未实现 show_screen 时为空操作。
*/
void display_screen_show(const display_screen_t *screen);

#ifdef __cplusplus
}
#endif

#endif /* DISPLAY_H */
