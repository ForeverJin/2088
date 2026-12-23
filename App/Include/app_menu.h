/************************************************************************************************/
/**
* @file               app_menu.h
* @author             2088 Project
* @brief              参数设置菜单（3 键，按《BS-9Y 按键调试说明书》实现）：
*                     M=SET（功能/确认），S=UP（加/上移），Z=DOWN（移位/减/下移）。
*                     菜单状态与操作结果经页面模型（app_menu_view.c → display_screen_show()）
*                     显示到当前编译选择的屏（rtconfig.h 的 DPS_DISPLAY_PANEL），菜单逻辑
*                     不随屏变化；同时保留 RTT 日志（前缀 menu:）便于调试。
*
*                     菜单由内部 10 ms 静态线程驱动，业务侧只需在初始化阶段调用
*                     app_menu_init()。
*
*                     交互（按说明书）：
*                       测量态   --短按 S/Z--> 切换显示模式（SHO：PV / 百分比 / 交替）
*                       测量态   --长按 SET 5 s--> 进入 PV 清零（NO / YES / RESET，30 s 超时）
*                       测量态   --短按 SET--> 5 位 PIN 输入页（30 s 超时回测量态）
*                       PIN 00001 --> 普通菜单：Adr / bot / Pty / Unt / dot / SHO / End
*                       PIN 00016 --> 高级菜单：dAL / oFS / COE / FIL / LAg / rSt / End
*                       PIN 00066 --> 生产菜单：dAt / Unt / dot / dPL / dPH / PGA /
*                                            LIn / AdL~Ad3 / AdH / bSL / bSH / ZrO /
*                                            dAL / P96 / P97 / End
*                       错误 PIN / 30 s 超时 --> 回测量态
*                       菜单项   --SET--> 进入编辑（闪烁），--UP/DOWN--> 调值/选项，
*                                            --SET--> 确认并回浏览；长按 SET 取消/返回
*                       任意菜单态 60 s 无按键 --> 放弃修改回测量态
*                       End      --UP/DOWN--> NSAVE / SAVE，--SET--> 确认退出；
*                                           仅 SAVE 把工作副本写回参数并 param_save()
*
*                     菜单整体在静态工作副本 s_work 上编辑，NSAVE/超时全部丢弃。
*                     rSt=1 且 End=SAVE 时执行 param_factory_reset()。
*                     PIN 输入沿用文档的移位输入：UP 加当前位，DOWN 短按移位、长按减。
*                     数值项编辑：SET 进入后 UP 加当前位，DOWN 短按移位、长按减当前位，
*                       DOWN 按住连发（长按 0.5 s 后）；枚举项 UP/DOWN 循环选项。
*                     P96 温度补偿标定、P97 多点拟合标定保留为生产菜单里的独立项，
*                       流程同前（见 app_cal.h / sensor_cal.h），结果写入 s_work，
*                       随 End=SAVE 一起提交；长按 SET 取消并释放会话。
*                     PV 清零 YES 把当前未减零点的压力存入 zero_offset（并备份旧值），
*                       RESET 恢复备份；两者立即 param_save()（与菜单的 End=SAVE 无关）。
*
**************************************************************************************************
* @attention
* 按键业务名称原理图未标注，以下映射是待实物核对的约定；改按键功能只需改这三个宏。
* 新硬件为 3 键：KEY1~KEY3（PB8 / PF1 / PF2，按下为低）。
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

/*-------------------------------------------defines--------------------------------------------*/
/* 按键业务映射（KEY1~KEY3：PB8 / PF1 / PF2）。
 * 新原理图只标 KEY1~KEY3，未标 SET/UP/DOWN；这里沿用旧版“左→右 DOWN/UP/SET”的顺序，
 * 实物核对后只改这三行。SET 兼作确认键：短按确认，长按返回/取消。 */
#define APP_MENU_KEY_SET                BSP_KEY3
#define APP_MENU_KEY_UP                 BSP_KEY2
#define APP_MENU_KEY_DOWN               BSP_KEY1

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化并启动参数菜单线程
* @retval RT_EOK 成功；其他值为 rt_thread_init 失败码
* @note   必须在 bsp_key_init()、param_init() 之后调用。
*         线程每 10 ms 扫描一次按键，使用 rt_thread_mdelay 让出 CPU。
*/
rt_err_t app_menu_init(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_MENU_H */
