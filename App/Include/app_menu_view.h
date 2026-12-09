/************************************************************************************************/
/**
* @file               app_menu_view.h
* @author             2088 Project
* @brief              参数菜单的页面模型（中间层）：把菜单状态翻译成屏幕无关的
*                     display_screen_t 并调用 display_screen_show()。
*
*                     版面：测量页、选号页、编辑页、枚举编辑、标定选点数、逐点采样、
*                     温度点、提示框。数值格式化、单位映射、小数位与进度换算只在本层做一次，
*                     两块屏（LCM59020 段码 / ST7567 点阵）的主值显示逻辑因此一致；
*                     具体屏的排版全部在显示后端里，本层不出现 DPS_DISPLAY_* 条件编译。
*
*                     本模块不保存菜单状态，只做一次性的“状态 → 屏幕”翻译；
*                     调用者是菜单线程，显示层约定单写者，因此不需要互斥。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef APP_MENU_VIEW_H
#define APP_MENU_VIEW_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "display.h"

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  视图类型
*/
typedef enum
{
    APP_MENU_VIEW_NORMAL = 0,       /**< 正常测量页 */
    APP_MENU_VIEW_SELECT,           /**< 菜单选号页 */
    APP_MENU_VIEW_EDIT,             /**< 参数编辑页（数值或枚举） */
    APP_MENU_VIEW_COUNT,            /**< P96/P97 标定：选压力/温度点数 */
    APP_MENU_VIEW_FIT_POINT,        /**< P97 拟合标定：逐点采样 */
    APP_MENU_VIEW_TCAL_TEMP,        /**< P96 温度补偿：温度点 */
    APP_MENU_VIEW_TCAL_POINT,       /**< P96 温度补偿：压力点 */
    APP_MENU_VIEW_FEEDBACK          /**< 操作结果提示（叠加在选号页上） */
} app_menu_view_t;

/**
* @brief  视图内容
* @note   数值单位约定：P3 等参数项按 P1/P2 换算，标定页（P96/P97）暂时固定 0.01 MPa，
*         温度 0.1 ℃，点数为计数值。
*/
typedef struct
{
    app_menu_view_t view;

    const char *name;               /**< 参数名（未定义编号为 RT_NULL） */
    uint8_t     number;             /**< P 编号 1~99 */
    int32_t     value;              /**< 当前值（压力/温度/点数/枚数值） */
    int32_t     min_value;          /**< 编辑下限 */
    int32_t     max_value;          /**< 编辑上限 */
    uint8_t     decimals;           /**< 数值小数位 */
    bool        action_item;        /**< P8/P98/P96/P97 等命令项 */
    bool        enum_item;          /**< 0/1 枚举项（P9 显示模式） */

    display_unit_t unit;            /**< 主值单位 */
    bool        value_valid;        /**< 主值是否有效（温度失效时显示 --） */

    uint8_t     index;              /**< 标定当前点（1 起） */
    uint8_t     total;              /**< 标定总点数/温度点数 */
    uint8_t     point;              /**< P96 当前压力点（1 起） */
    uint8_t     point_total;        /**< P96 压力点数 */
    uint16_t    filled;             /**< P96 已采格数 */
    uint16_t    cells;              /**< P96 总格数 */

    bool        waiting;            /**< 正在等待稳定/采样 */

    bool        toast_ok;           /**< 提示：true=成功，false=失败 */
    int8_t      toast_code;         /**< 失败码（取正值，生成 E-n） */
    const char *toast_detail;       /**< 失败原因短文本（如 "SAVE FAIL"） */
} app_menu_view_info_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  压力单位代码 → 显示层单位
* @param  unit_code P1 的 PARAM_UNIT_* 代码（越界回落到 MPa）
* @retval display_unit_t
* @note   供菜单状态机把 P1 单位同步到编辑页/选号页。
*/
display_unit_t app_menu_view_unit_from_code(int32_t unit_code);

/**
* @brief  显示一屏菜单/测量界面
* @param  info 视图内容（非空）
* @retval 无
* @note   只应在菜单线程调用；内部调用 display_screen_show()，后端负责刷屏。
*/
void app_menu_view_show(const app_menu_view_info_t *info);

#ifdef __cplusplus
}
#endif

#endif /* APP_MENU_VIEW_H */
