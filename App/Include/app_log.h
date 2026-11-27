/************************************************************************************************/
/**
* @file               app_log.h
* @author             2088 Project
* @brief              日志线程：周期把整机运行状态打印成一行到 RTT 通道 0，带编译期与运行期开关。
*
*                     线程只做“周期状态快照”，不接管其它模块的事件日志：
*                       - 报警跳变（app_alarm.c）、菜单操作（app_menu.c）仍直接 rt_kprintf，
*                         RTT 默认是 NO_BLOCK_SKIP 模式，不会阻塞调用线程；
*                       - 本线程负责随时间变化的状态：运行时长、压力/重量、原始值、标定状态、
*                         报警码、两路检测输入、继电器线圈。
*
*                     输出格式（单行，RT_CONSOLEBUF_SIZE=96，行长控制在 70 字符以内）：
*                       L <秒>s P=<压力> W=<重量> r=<原始值> c=<标定有效> s=<饱和> a=<报警码> i=<in1><in2> R=<继电器> T=<温度>
*                     P 是滤波后压力（0.01 MPa）；W 始终按 P10～P13 换算（0.01 t），与 P9 无关，
*                     因此压力模式下也能同时看到称重结果。采样无效时 P/W 显示 "----"、c=0。
*                     T 是 PT100 温度（0.1 °C，如 25.3 / -5.0）；温度无效时显示 "--"。
*
**************************************************************************************************
* @attention
* 两层开关：
*   1. 编译期 DPS_USING_LOG（rtconfig.h）
*      0 = 整个线程剔除，app_log_* 退化为空实现；
*      1 = 编译进镜像，但还必须 DPS_USING_RTT=1 才会真正创建线程（没有控制台就没有日志）。
*   2. 运行期 app_log_set_enabled()，或向 RTT 通道 0 的下行缓冲发送命令（逐行）：
*        log on   开（默认）
*        log off  关（线程仍然存活，每秒轮询命令，可再次打开）
*      线程关闭时只保留命令轮询，不产生任何输出。
*
* 线程参数：优先级 25（低于测量 20，不抢占采集/报警）、静态栈 512 B、周期 1 s。
* 日志线程读测量结果通过 app_measure_snapshot()（关中断快照），不访问 CS1237 总线。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef APP_LOG_H
#define APP_LOG_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <stdbool.h>

/*-------------------------------------------defines--------------------------------------------*/
#define APP_LOG_THREAD_STACK_SIZE       (512)       /* Keil callgraph 最深 356 B（含 rt_snprintf），另留上下文/余量 */
#define APP_LOG_THREAD_PRIORITY         (25)        /* 低于 measure(20)，高于 idle */
#define APP_LOG_THREAD_TIMESLICE        (10)
#define APP_LOG_PERIOD_MS               (1000U)     /* 状态行周期 */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化并启动日志线程
* @retval RT_EOK 成功（编译期关闭或 RTT 关闭时也返回 RT_EOK，只是不创建线程）
* @retval 其他 rt_thread_init 失败码
* @note   在 main() 中、param_init() 之后调用；不依赖参数内容。
*/
rt_err_t app_log_init(void);

/**
* @brief  运行期开关日志输出
* @param  on true=输出状态行，false=静默
* @retval 无
* @note   编译期关闭时为空实现。关闭后线程仍每秒轮询一次 RTT 下行命令，可再次打开。
*/
void app_log_set_enabled(bool on);

/**
* @brief  查询日志输出是否打开
* @retval true=在输出
*/
bool app_log_is_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_LOG_H */
