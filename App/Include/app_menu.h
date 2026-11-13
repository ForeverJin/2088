/************************************************************************************************/
/**
* @file               app_menu.h
* @author             Digital Pressure Switch Project
* @brief              参数设置菜单：四个按键 + 四位数码管，覆盖 P1～P18。
*
*                     菜单由内部 10 ms 静态线程驱动，业务侧只需在初始化阶段调用
*                     app_menu_init()，并在正常显示时通过 app_menu_set_normal_value()
*                     提供当前测量值。
*
*                     交互（两级菜单）：
*                       正常显示 --短按SET--> 选择参数(P01..P18, P99)
*                       选择态   --UP/DOWN--> 切换参数
*                       选择态   --短按CONFIRM--> 编辑数值（P8 为保存动作，P99 为三点标定）
*                       编辑态   --UP/DOWN--> 增减（长按连发）
*                       编辑态   --短按CONFIRM--> 写回 RAM，回到选择态
*                       选择态 P98 --短按CONFIRM--> 零点清零（采集当前压力存为 DIFF 并保存）
*                       正常显示 --短按CONFIRM--> 手动恢复报警（P7=0 时有效）
*                       任意菜单态 --长按CONFIRM--> 返回正常显示
*                     正常显示态若有报警锁存，优先显示报警代码 E.1～E.5（见 app_alarm.h）。
*
**************************************************************************************************
* @attention
* 按键业务名称原理图未标注，以下映射是待实物核对的约定；改按键功能只需改这四个宏。
* P8 是“保存全部参数”命令，不进入编辑态，确认时直接调用 param_save()。
* P99 进入三点标定：每点先编辑已知压力（0.01 MPa），确认时采样当前 ADC；
*   第一、二点确认后自动切到下一点并直接显示该点压力，第三点确认后校验并自动保存。
* 编辑确认只更新 RAM 运行值；必须再选择 P8 才写入 Flash，掉电后按最后一次 P8 保存恢复。
* 动作项例外：P98 零点清零与 P99 标定完成会自动保存（丢失后无法从其它参数恢复）。
* P99 重新标定时会自动清零已存的 P98 零点，避免旧零点与新标定叠加。
* P5/P6/P16 按 0.01 MPa（P9=1 时 P5/P6 为 0.01 t）存储并以 2 位小数编辑，范围/步长见
* app_menu.c 的 s_menu_items[]。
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
#define APP_MENU_KEY_SET                BSP_KEY1
#define APP_MENU_KEY_UP                 BSP_KEY2
#define APP_MENU_KEY_DOWN               BSP_KEY3
#define APP_MENU_KEY_CONFIRM            BSP_KEY4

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
