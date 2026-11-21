/************************************************************************************************/
/**
* @file               app_menu.h
* @author             Digital Pressure Switch Project
* @brief              参数设置菜单：四个按键 + 四位数码管，参数 P1～P18（密码页编号 P01～P99 连续可选）。
*
*                     菜单由内部 10 ms 静态线程驱动，业务侧只需在初始化阶段调用
*                     app_menu_init()，并在正常显示时通过 app_menu_set_normal_value()
*                     提供当前测量值。
*
*                     交互（密码页 + 参数设置页）：
*                       正常显示 --短按SET(菜单键)--> 密码页(P01..P99 连续可选)
*                       密码页   --UP/DOWN--> 切换参数号
*                       密码页   --短按CONFIRM(确定键)--> 进入参数设置页 / 执行动作项
*                       密码页   --短按SET--> 返回正常显示；长按CONFIRM/30s 超时--> 正常显示
*                       参数页   --短按SET--> 选位（范围由参数范围决定）
*                       参数页   --UP/DOWN--> 按选中位增减（长按连发）
*                       参数页   --短按CONFIRM--> 写回参数并立即 param_save()，成功直接回密码页；失败提示 E-n 后回密码页
*                       参数页   --长按CONFIRM/30s 超时--> 返回正常显示
*                       密码页 P98 --短按CONFIRM--> 零点清零并保存，回密码页
*                       正常显示 --短按CONFIRM--> 手动恢复报警（P7=0 时有效）
*                     正常显示态若有报警锁存，优先显示报警代码 E.1～E.5（见 app_alarm.h）。
*
**************************************************************************************************
* @attention
* 按键业务名称原理图未标注，以下映射是待实物核对的约定；改按键功能只需改这四个宏。
* 密码页按 P01…P99 连续显示，UP/DOWN 逐个选择；参数号即“密码”。
* 有定义的编号为 P1～P18、P8（保存）与 P98/P99；P19～P97 可选中但确定键不执行动作。
* 参数页 CONFIRM 立即 param_save() 写 Flash；P8 保留为“保存全部”的快捷命令。
* 参数页选位范围由 max_value 的位数决定：≤9 仅个位；≤99 个位/十位；
*   ≤999 个位/十位/百位；≤9999 四位。2 位小数参数（P5/P6/P16）按 0.01 存储，
*   对应 0.01/0.10/1.00/10.00 四档。选中位为空时以 0 闪烁提示，避免看不出选在哪一位。
* P99 进入三点标定（对照参考工程操作习惯）：
*   每点进入先显示 A/B/C 约 1 秒，随后显示数值（0.01 MPa，两位小数）；
*   SET 选位，UP/DOWN 按选中位增减；CONFIRM 采样当前原始值并进入下一点；
*   第三点 CONFIRM 后统一校验并保存，结果提示后回密码页；标定页不参与 30 秒超时；
*   长按 CONFIRM 取消并回正常显示；采样失败停留当前点并提示 E-3，校验失败显示 E-4。
* P99 重新标定时会自动清零已存的 P98 零点，避免旧零点与新标定叠加。
* P5/P6/P16 按 0.01 MPa（P9=1 时 P5/P6 为 0.01 t）存储，范围见 app_menu.c 的
* s_menu_items[]。
*
* 注意：SET 在密码页返回正常显示，在参数页/P99 标定页作为“移位”键；
* CONFIRM 在参数页保存并回密码页，在 P99 标定页确认当前点。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef APP_MENU_H
#define APP_MENU_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "bsp_key.h"
#include "bsp_seg.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 按键业务映射（SW1~SW4 / PA3~PA6），实物核对后只改这里 */
#define APP_MENU_KEY_SET                BSP_KEY4
#define APP_MENU_KEY_UP                 BSP_KEY3
#define APP_MENU_KEY_DOWN               BSP_KEY2
#define APP_MENU_KEY_CONFIRM            BSP_KEY1

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化并启动参数菜单线程
* @retval RT_EOK 成功；其他值为 rt_thread_init 失败码
* @note   必须在 bsp_key_init()、bsp_seg_init()、param_init() 之后调用。
*         线程每 10 ms 扫描一次按键，使用 rt_thread_mdelay 让出 CPU。
*/
rt_err_t app_menu_init(void);

/**
* @brief  更新正常显示值（菜单处于正常显示态时生效）
* @param  value    显示值，固定小数位格式；decimals=2 时 value 单位为 0.01
* @param  decimals 小数位数 0~3（压力传 2）
* @param  valid    标定/采样是否有效；false 时显示 "----"
* @retval 无
* @note   供测量线程调用；内部关中断更新 value/decimals/valid，避免菜单线程读到撕裂的数据。
*         菜单打开期间该值不显示。超范围（负数或 >9999）同样显示 "----"。
*/
void app_menu_set_normal_value(int32_t value, uint8_t decimals, bool valid);

#ifdef __cplusplus
}
#endif

#endif /* APP_MENU_H */
