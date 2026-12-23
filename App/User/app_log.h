/************************************************************************************************/
/**
* @file               app_log.h
* @author             2088 Project
* @brief              日志服务：周期把整机运行状态打印成一行到 RTT 通道 0，带编译期与运行期开关。
*
*                     不单独建线程：菜单线程每轮（10 ms）调用 app_log_service()，
*                     服务内部按 rt_tick_get() 每 APP_LOG_PERIOD_MS（当前 500 ms，2 Hz）打一行。
*                     日志只做“周期状态快照”，不接管其它模块的事件日志：
*                       - 菜单操作（app_menu.c）仍直接 rt_kprintf，
*                         RTT 默认是 NO_BLOCK_SKIP 模式，不会阻塞调用线程；
*                       - 本服务负责随时间变化的状态：运行时长、压力、原始值、标定状态。
*
*                     输出格式（单行，RT_CONSOLEBUF_SIZE=96，行长控制在 70 字符以内）：
*                       L <秒>s P=<压力> r=<原始值> c=<标定有效> s=<饱和> T=<温度>
*                     P 是换算后压力（内部 kPa 转为 0.01 MPa）；采样无效时 P 显示 "----"、c=0。
*                     T 是 GX1832 温度（0.1 °C，如 25.3 / -5.0）；温度无效时显示 "--"。
*
**************************************************************************************************
* @attention
* 两层开关：
*   1. 编译期 DPS_USING_LOG（rtconfig.h）
*      0 = 整个服务剔除（静态缓冲、命令解析、状态行都不编译），app_log_* 退化为空实现；
*      1 = 编译进镜像，但还必须 DPS_USING_RTT=1 才真正轮询/打印（没有控制台就没有日志）。
*   2. 运行期 app_log_set_enabled()，或向 RTT 通道 0 的下行缓冲发送命令（逐行）：
*        log on   开（默认）
*        log off  关（服务仍每 1 s 轮询命令，可再次打开）
*      关闭时只保留命令轮询，不产生任何输出。
*
* 资源：不占线程栈/TCB；只有 16 B 命令缓冲 + 4 B 节拍 + 开关变量。
* 日志服务读测量结果通过 app_measure_snapshot()（关中断快照），不访问 JHM1400F 总线。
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
#define APP_LOG_PERIOD_MS               (500U)      /* 状态行周期（2 Hz，便于观察原始码） */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化日志服务（不创建线程）
* @retval RT_EOK 成功（编译期关闭或 RTT 关闭时也返回 RT_EOK）
* @note   在 main() 中、param_init() 之后调用；不依赖参数内容。
*/
rt_err_t app_log_init(void);

/**
* @brief  日志服务：轮询 RTT 下行命令，并按 APP_LOG_PERIOD_MS 打印状态行
* @retval 无
* @note   由菜单线程每轮（10 ms）调用；不建线程、不阻塞。
*         编译期关闭或 RTT 关闭时为空实现，调用点也一并条件编译剔除。
*/
void app_log_service(void);

/**
* @brief  运行期开关日志输出
* @param  on true=输出状态行，false=静默
* @retval 无
* @note   编译期关闭时为空实现。关闭后服务仍持续轮询 RTT 下行命令，可再次打开。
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
