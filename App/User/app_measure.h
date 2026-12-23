/************************************************************************************************/
/**
* @file               app_measure.h
* @author             2088 Project
* @brief              测量处理层：灵敏度/偏移换算、FIL 滤波、零满屏蔽、超量程报警、
*                     SHO 百分比与 Unt/dot 显示换算。
*
*                     纯计算模块，不访问总线、不建线程。由测量线程每 APP_MEASURE_PERIOD_MS
*                     调用一次 app_measure_update()，把一次 sensor_value_t 加工成业务层可直接
*                     使用的工程量：
*                       - m->pressure   最终压力，kPa（已含 COE/oFS/FIL/ZrO，485 与显示共用）
*                       - m->value      按用户单位/小数位换算后的显示整数
*                       - m->percent_permille  按 bSL/bSH 计算的百分比（0~1000 表示 0~100.0%）
*                       - m->alarm      超量程报警（dAL）
*
*                     内部压力统一 kPa；Unt/dot 只影响显示值。
*
**************************************************************************************************
* @attention
* 工程约定（需求文档未给出数值的点）：
*   1. 压力链顺序：sensor 已减 zero_offset → × COE → + oFS → FIL 一阶低通 → ZrO 吸附。
*   2. FIL 三档时间常数：低=0 ms（直通）、中=100 ms、高=500 ms；Ts = 100 ms。
*   3. 百分比：(P - bSL) / (bSH - bSL) × 1000，限幅 0~1000。
*   4. dAL：P > bSH + 量程/4 或 P < bSL - 量程/4（文档“上限 125% / 下限 25%”的量程口径）。
*   5. ZrO：距 bSL/bSH 不足量程 × ZrO% 时吸附到端点。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef APP_MEASURE_H
#define APP_MEASURE_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "param.h"
#include "sensor.h"

/*-------------------------------------------defines--------------------------------------------*/
#define APP_MEASURE_PERIOD_MS           (100U)      /* 测量线程周期，也是滤波的采样周期 Ts */
#define APP_MEASURE_DECIMALS            (2U)        /* 无效结果默认小数位 */
#define APP_MEASURE_VALUE_MAX           (SENSOR_PRESSURE_MAX) /* 压力上下限，kPa */
#define APP_MEASURE_UNIT_VALUE_MAX      (99999L)    /* 面板主值的最大整数（5 位，不计小数点） */
#define APP_MEASURE_UNIT_VALUE_MIN      (-19999L)   /* 面板主值的最小整数（说明书显示范围 -19999~99999） */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  一次测量处理结果
*/
typedef struct
{
    int32_t pressure;                               /**< 最终压力，kPa（已含 COE/oFS/FIL/ZrO） */
    int32_t value;                                  /**< 按 Unt/dot 换算后的显示整数 */
    int32_t percent_permille;                       /**< 0~1000 表示 0~100.0% */
    int32_t raw;                                    /**< 本次采样的 ADC 原始值（日志用） */
    uint8_t decimals;                               /**< value 的显示小数位 */
    bool    valid;                                  /**< 采样成功且标定有效 */
    bool    saturated;                              /**< 原始值超出标定跨度（压力已外推） */
    bool    alarm;                                  /**< 超量程报警（dAL 打开时有效） */
} app_measure_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  清空滤波状态，下一次有效采样重新建立
* @retval 无
* @note   采样超时/标定失效时由测量线程调用，避免把断线前后的数据平滑到一起。
*/
void app_measure_reset(void);

/**
* @brief  生成一次“无效”结果（采样失败分支）
* @param  out 输出结果（非空）
* @retval 无
*/
void app_measure_mark_invalid(app_measure_t *out);

/**
* @brief  处理一次成功采样：COE/oFS → FIL → ZrO → 显示换算/百分比/报警
* @param  sample 传感器结果（非空）
* @param  param  参数工作副本（非空）
* @param  out    输出结果（非空）
* @retval 无
* @note   仅测量线程调用。
*/
void app_measure_update(const sensor_value_t *sample, const dps_param_t *param, app_measure_t *out);

/**
* @brief  当前是否处于超量程报警
* @retval true=最近一次有效采样处于 dAL 报警且开关打开
* @note   关中断读取快照，可在任意线程调用；不拷贝整个 app_measure_t。
*/
bool app_measure_alarm_active(void);

/**
* @brief  取最近一次处理结果（日志服务/485/页面模型用）
* @param  out 输出结果（非空）
* @retval 无
* @note   关中断整体拷贝，可在测量线程之外的线程调用；尚未处理过任何采样时为全 0、valid=false。
*/
void app_measure_snapshot(app_measure_t *out);

/**
* @brief  把内部压力（kPa）换算成 Unt 单位、dot 小数位的显示值
* @param  pressure 压力，kPa（允许负值）
* @param  unit     Unt 单位代码（PARAM_UNIT_*）
* @param  decimals dot 小数位（0~4）
* @param  out_decimals 输出：实际小数位
* @retval int32_t  显示整数；绝对值超过 99999 时钳位
* @note   正常测量页、生产菜单的 dPL/dPH/bSL/bSH 等共用。非法单位代码回落 MPa。
*/
int32_t app_measure_pressure_to_display(int32_t pressure, int32_t unit, int32_t decimals,
                                        uint8_t *out_decimals);

/**
* @brief  把 Unt 单位、dot 小数位的显示值换算回内部压力（kPa）
* @param  value    显示整数（允许负值）
* @param  unit     Unt 单位代码（PARAM_UNIT_*）
* @param  decimals dot 小数位（0~4）
* @retval int32_t  压力，kPa；结果钳位到 ±SENSOR_PRESSURE_MAX
*/
int32_t app_measure_display_to_pressure(int32_t value, int32_t unit, int32_t decimals);

/**
* @brief  计算当前单位/量程下允许的最大小数位（说明书 dot 自动限制）
* @param  unit       Unt 单位代码（PARAM_UNIT_*）
* @param  range_low  标定量程下限，kPa
* @param  range_high 标定量程上限，kPa
* @retval uint8_t    允许的最大 dot（0~4），保证最大显示值不超过 5 位
* @note   按标定范围两端绝对值的较大者换算到该单位，取能放进 99999 的最大小数位。
*/
uint8_t app_measure_dot_limit(int32_t unit, int32_t range_low, int32_t range_high);

/**
* @brief  计算某单位/小数位下菜单压力输入可表示的最小/最大显示整数
* @param  unit         Unt 单位代码
* @param  decimals     dot 小数位
* @param  min_display  输出：最小显示整数（已按显示范围钳位）
* @param  max_display  输出：最大显示整数（已按内部压力 ±SENSOR_PRESSURE_MAX 限制）
* @note   用于菜单编辑范围与校验，避免输入值在换算回 kPa 时被静默钳位。
*/
void app_measure_display_limits(int32_t unit, int32_t decimals,
                                int32_t *min_display, int32_t *max_display);

#ifdef __cplusplus
}
#endif

#endif /* APP_MEASURE_H */
