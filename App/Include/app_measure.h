/************************************************************************************************/
/**
* @file               app_measure.h
* @author             2088 Project
* @brief              测量处理层：P17 滤波、P9 压力/重量选择、P1 显示单位与 P2 小数位换算。
*
*                     纯计算模块，不访问总线、不建线程。由测量线程每 APP_MEASURE_PERIOD_MS
*                     调用一次 app_measure_update()，把一次 sensor_value_t 加工成业务层可直接
*                     使用的工程量：
*                       - m->pressure  滤波后压力，kPa（E.5 与压力显示）
*                       - m->value     当前显示模式下的工程量：P9=1 时为重量 0.01 t；
*                                      P9=0 时按 P1 换算成所选单位的整数（单位见 PARAM_UNIT_*）
*                       - m->decimals  显示小数位（P2，0~2）
*
*                     P1/P2 只影响面板显示：pressure、重量快照仍按 kPa / 0.01 t 保存，
*                     日志与 485 寄存器在各自模块里换算成文档约定的单位。
*
**************************************************************************************************
* @attention
* 工程约定（说明书 Q-12/Q-14 未定义，待产品确认后只需改本文件）：
*   1. P17“过滤波动积分时间”按一阶低通实现，时间常数 tau = P17 × 20 ms：
*      alpha = Ts / (Ts + tau)，Ts = APP_MEASURE_PERIOD_MS。P17 = 0 时不滤波。
*      说明书未规定采样周期，按 JHM1400F OSR=128（含 100 ms 线程周期约 170 ms
*      一次采样）取 Ts = 100 ms 的工程约定，P17 的一个单位小于一个采样周期时实际效果按
*      最强一档（alpha 接近 1）处理。
*   2. 重量换算（P9=1）：
*        m_kg = P(kPa) × D(mm)² × 缸数 / 12490
*        W_kg = m_kg × P12/1000 − P13
*        显示 = W_kg / 10（0.01 t）
*      12490 由 π/4 ÷ 9.80665 的倒数取整得到（压力单位 kPa、面积单位 mm²），
*      误差 < 0.5%。P12 为千分比倍率（1000 = 1.0），P13 为平台自重（kg）。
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
#define APP_MEASURE_DECIMALS            (2U)        /* 无效结果/重量默认小数位 */
#define APP_MEASURE_VALUE_MAX           (SENSOR_PRESSURE_MAX) /* 内部压力上限，kPa（99.99 MPa） */
#define APP_MEASURE_WEIGHT_MAX          (9999L)     /* 重量上限，0.01 t（99.99 t） */
#define APP_MEASURE_UNIT_VALUE_MAX      (99999L)    /* 面板主值的最大整数（5 位，不计小数点；两块屏共用） */

/* 重量换算常数，见文件头说明 */
#define APP_WEIGHT_KG_DIVISOR           (12490L)    /* kg = P(kPa) × D² × n / 12490 */
#define APP_WEIGHT_RATIO_SCALE          (1000L)     /* P12：1000 = 1.0 倍 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  一次测量处理结果
*/
typedef struct
{
    int32_t pressure;                               /**< 滤波后压力，kPa（与 P1 无关） */
    int32_t value;                                  /**< 当前工程量：P9=1 重量 0.01 t；P9=0 按 P1 单位换算 */
    int32_t raw;                                    /**< 本次采样的 ADC 原始值（日志用） */
    uint8_t decimals;                               /**< value 的显示小数位（P2，0~2） */
    bool    valid;                                  /**< 采样成功且标定有效 */
    bool    saturated;                              /**< 原始值超出标定跨度（压力已外推） */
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
* @note   置 valid=false 并清空滤波状态；下一次有效采样从该点重新起步，避免断线前后拖尾。
*/
void app_measure_mark_invalid(app_measure_t *out);

/**
* @brief  处理一次成功采样：滤波 → 模式选择 → 重量换算
* @param  sample 传感器结果（非空）
* @param  param  参数工作副本（非空）
* @param  out    输出结果（非空）
* @retval 无
* @note   仅测量线程调用。未标定时 pressure=0、valid=false，但仍写入状态供报警层跳过判定。
*/
void app_measure_update(const sensor_value_t *sample, const dps_param_t *param, app_measure_t *out);

/**
* @brief  取最近一次处理结果（日志服务用）
* @param  out 输出结果（非空）
* @retval 无
* @note   关中断整体拷贝，可在测量线程之外的线程调用；尚未处理过任何采样时为全 0、valid=false。
*/
void app_measure_snapshot(app_measure_t *out);

/**
* @brief  取最近一次重量（与 P9 无关）
* @retval int32_t 重量，0.01 t；未标定/未配置时为 0
* @note   测量线程在 app_measure_update() 里算好，日志服务与 485 线程直接读，
*         避免在别的线程重跑 int64 除法。
*/
int32_t app_measure_last_weight(void);

/**
* @brief  压力换算为重量
* @param  pressure 压力，kPa
* @param  param    参数工作副本（P10～P13）
* @retval int32_t  重量，0.01 t；参数不全或结果为负时返回 0
* @note   公式与常数见文件头；P10/P11/P12 任一为 0 视为未配置，返回 0。
*/
int32_t app_measure_pressure_to_weight(int32_t pressure, const dps_param_t *param);

/**
* @brief  把内部压力（kPa）换算成 P1 单位、P2 小数位的显示值
* @param  pressure 压力，kPa（允许负值，供 P3 手动补偿使用）
* @param  unit     P1 单位代码（PARAM_UNIT_*）
* @param  decimals P2 小数位（0~2）
* @param  out_decimals 输出：实际小数位
* @retval int32_t  显示整数；绝对值超过 99999 时钳位
* @note   正常测量页、菜单 P3 共用。非法单位代码回落 MPa。
*/
int32_t app_measure_pressure_to_display(int32_t pressure, int32_t unit, int32_t decimals,
                                        uint8_t *out_decimals);

/**
* @brief  把 P1 单位、P2 小数位的显示值换算回内部压力（kPa）
* @param  value    显示整数（允许负值）
* @param  unit     P1 单位代码（PARAM_UNIT_*）
* @param  decimals P2 小数位（0~2）
* @retval int32_t  压力，kPa；结果钳位到 ±SENSOR_PRESSURE_MAX
* @note   P3 手动补偿保存时使用；与 app_measure_pressure_to_display() 互为逆运算。
*/
int32_t app_measure_display_to_pressure(int32_t value, int32_t unit, int32_t decimals);

#ifdef __cplusplus
}
#endif

#endif /* APP_MEASURE_H */
