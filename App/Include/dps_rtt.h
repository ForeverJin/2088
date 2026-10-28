/************************************************************************************************/
/**
* @file               dps_rtt.h
* @author             Digital Pressure Switch Project
* @brief              SEGGER RTT 统一入口：按 DPS_USING_RTT 门控，路径按文件
*                     相对定位（不依赖工程 include path，MDK/EIDE 通吃）。
*
**************************************************************************************************
* @attention
* 输出通道开关 DPS_USING_RTT 定义在 rtconfig.h：
*   1 = 系统日志/调试/故障打印全部走 RTT 通道0（rt_hw_console_output 与 fault_putc）；
*       上位机用 J-Link RTT Viewer 或 rtt 工具读取
*   0 = RTT 整体编译剔除，无任何控制台输出（rt_kprintf 格式化后丢弃）
*
* 应用代码不要直接 #include "SEGGER_RTT.h"，统一经由本头文件，
* 这样切换输出通道时只需改 rtconfig.h 一处。
**************************************************************************************************
*/

/* 防止头文件重复包含 */
#ifndef DPS_RTT_H
#define DPS_RTT_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "rtconfig.h"

#if DPS_USING_RTT
/* 本头文件位于 App/Include/，RTT源码在工程根 segger-rtt/ 下 */
#include "../../segger-rtt/RTT/SEGGER_RTT.h"
#endif

#ifdef __cplusplus
}
#endif

#endif /* DPS_RTT_H */
