/************************************************************************************************/
/**
* @file               app_alarm.h
* @author             Digital Pressure Switch Project
* @brief              检测与报警层：E.1～E.5 判定、锁存/恢复、继电器输出、指示灯。
*
*                     数据流：
*                       测量线程 --每 100ms--> app_measure_update() --> app_measure_t
*                                --> app_alarm_update() --> 继电器/指示灯/显示码
*                       菜单线程 --短按确认--> app_alarm_confirm()（仅置请求标志）
*
*                     单写者约定：报警状态机只由测量线程推进；菜单线程只写一个关中断保护的
*                     “手动恢复请求”标志，并读取显示码。
*
**************************************************************************************************
* @attention
* 工程约定（说明书 Q-01～Q-08、Q-17 未定义，待产品确认后只需改本文件）：
*   1. E.1/E.2（防挤压）：检测输入由断开变为接通的瞬间把当前工程量记为基准；
*      上升通道 值−基准 ≥ thr(P1) 持续 P3 秒 → E.1；下降通道 基准−值 ≥ thr(P2) 持续 P4 秒 → E.2。
*      输入断开后基准失效、计时清零；已锁存的报警不受输入断开影响。
*      P3/P4 解释为“超限持续时间”（不是使能后的屏蔽时间，也不是输出延时）。
*   2. E.3（超载上限）/ E.4（低于下限，防坠）/ E.5（极限压力）：
*      E.3、E.5 始终检测；E.4 仅在任一检测输入有效时检测，避免待机低压误报。
*      E.3/E.4 比较当前工程量（压力或重量），E.5 恒比较压力（P16 固定 MPa）。见 app_measure.h。
*   3. 阈值参数为 0 视为该功能关闭：默认值全为 0，不能一上电就报警。
*   4. 确认时间：E.3/E.4/E.5 需持续 APP_ALARM_CONFIRM_TICKS（300 ms）；回差取阈值的 1/16。
*   5. 恢复：P7=1 条件消失即自动清除；P7=0 保持锁存，正常显示态短按确认键清除。
*      清除后必须先等条件消失（armed=true）才可能再次触发，避免原因未消失时反复报警。
*   6. 继电器：P18=0（常闭）正常吸合、报警释放；P18=1（常开）正常释放、报警吸合。
*      复位/上电默认释放，落在安全侧。
*   7. 显示优先级：E.1 > E.2 > E.5 > E.3 > E.4（人身安全的防挤压优先），多个报警共用继电器。
*   8. 指示灯与面板“运行/检测/超载”的对应关系原理图未标注，集中在本文件宏中，实物核对后只改宏。
*   9. 采样无效（断线/超时/未标定）时不新建基准、不判定新报警、不清除已锁存报警。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef APP_ALARM_H
#define APP_ALARM_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "app_measure.h"
#include "bsp_gpio.h"
#include "param.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 采样无效时，超出阈值需持续的时间（单位：测量周期 100 ms） */
#define APP_ALARM_CONFIRM_TICKS         (3U)        /* 300 ms */
#define APP_ALARM_HYST_DIV              (16)        /* 回差 = 阈值 / 16，最小 1 */
#define APP_ALARM_TICKS_PER_SECOND      ((uint16_t)(1000U / APP_MEASURE_PERIOD_MS))

/* 面板指示与硬件指示灯的对应关系（原理图未标注，实物核对后只改这里） */
#define APP_ALARM_LED_RUN               BSP_LED2    /* 运行：无报警时点亮 */
#define APP_ALARM_LED_DETECT            BSP_LED3    /* 检测：检测输入有效或 E.1/E.2 锁存 */
#define APP_ALARM_LED_OVERLOAD          BSP_LED4    /* 超载：E.3/E.5 锁存 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  报警代码（与说明书 E.1～E.5 一一对应）
*/
typedef enum
{
    APP_ALARM_NONE = 0,                             /**< 无报警 */
    APP_ALARM_E1,                                   /**< E.1 上升防挤压 */
    APP_ALARM_E2,                                   /**< E.2 下降防挤压 */
    APP_ALARM_E3,                                   /**< E.3 超出压力上限（超载） */
    APP_ALARM_E4,                                   /**< E.4 低于压力下限（防坠） */
    APP_ALARM_E5,                                   /**< E.5 超出极限压力 */
    APP_ALARM_CODE_NUM
} app_alarm_code_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化报警层：清状态，按 P18 设置继电器初始状态，指示灯复位
* @retval 无
* @note   必须在 param_init() 之后、测量线程启动之前调用；不可在中断中调用。
*/
void app_alarm_init(void);

/**
* @brief  推进报警状态机（每 APP_MEASURE_PERIOD_MS 调用一次）
* @param  meas  测量处理结果
* @param  param 参数工作副本
* @retval 无
* @note   仅测量线程调用。内部会读检测输入、驱动继电器与指示灯。
*/
void app_alarm_update(const app_measure_t *meas, const dps_param_t *param);

/**
* @brief  请求手动恢复（正常显示态短按确认键）
* @retval 无
* @note   可在菜单线程调用；实际清除在测量线程的下一次 app_alarm_update() 中完成。
*         P7=1（自动恢复）时该请求被忽略。
*/
void app_alarm_confirm(void);

/**
* @brief  是否有任意报警处于锁存状态
* @retval true=有报警
*/
bool app_alarm_is_active(void);

/**
* @brief  当前应显示的报警代码（已按优先级排序）
* @retval APP_ALARM_NONE 表示正常显示测量值
* @note   可在菜单线程调用；内部关中断读单字节快照。
*/
app_alarm_code_t app_alarm_display_code(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_ALARM_H */
