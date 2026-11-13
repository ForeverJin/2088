/************************************************************************************************/
/**
* @file               app_measure.h
* @author             Digital Pressure Switch Project
* @brief              测量处理层：P17 滤波、P9 压力/重量选择、P1/P2 灵敏度换算。
*
*                     纯计算模块，不访问总线、不建线程。由测量线程每 APP_MEASURE_PERIOD_MS
*                     调用一次 app_measure_update()，把一次 sensor_value_t 加工成业务层可直接
*                     使用的工程量：
*                       - m->pressure  滤波后压力，0.01 MPa（E.5 与压力显示）
*                       - m->value     当前显示模式下的工程量：压力 0.01 MPa，或重量 0.01 t
*                       - m->decimals  显示小数位（恒为 2）
*
**************************************************************************************************
* @attention
* 工程约定（说明书 Q-12/Q-14 未定义，待产品确认后只需改本文件）：
*   1. P17“过滤波动积分时间”按一阶低通实现，时间常数 tau = P17 × 20 ms：
*      alpha = Ts / (Ts + tau)，Ts = APP_MEASURE_PERIOD_MS。P17 = 0 时不滤波。
*      说明书未规定采样周期，HX710B 为 10 Hz，故 Ts 取 100 ms，P17 的一个单位小于一个采样
*      周期时实际效果按最强一档（alpha 接近 1）处理。
*   2. 重量换算（P9=1）：
*        m_kg = P(0.01MPa) × D(mm)² × 缸数 / 1249
*        W_kg = m_kg × P12/1000 − P13
*        显示 = W_kg / 10（0.01 t）
*      1249 由 π/4 ÷ 9.80665 的倒数取整得到（压力单位 0.01 MPa、面积单位 mm²），
*      误差 < 0.5%。P12 为千分比倍率（1000 = 1.0），P13 为平台自重（kg）。
*   3. 阈值换算：P9=0 时 P1/P2 的比例参数 × 0.0024 MPa = × 24/100（0.01 MPa 单位）；
*      P9=1 时 P1/P2 为 kg，换算成 0.01 t（/10）。换算向上取整，因此只要 P1/P2 非 0
*      通道就启用：压力模式最小阈值 0.01 MPa，重量模式最小阈值 10 kg。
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
#define APP_MEASURE_DECIMALS            (2U)        /* 压力 0.01 MPa / 重量 0.01 t，均 2 位小数 */
#define APP_MEASURE_VALUE_MAX           (SENSOR_PRESSURE_MAX) /* 四位数码管上限 9999 */

/* 重量换算常数，见文件头说明 */
#define APP_WEIGHT_KG_DIVISOR           (1249L)     /* kg = P × D² × n / 1249 */
#define APP_WEIGHT_RATIO_SCALE          (1000L)     /* P12：1000 = 1.0 倍 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  一次测量处理结果
*/
typedef struct
{
    int32_t pressure;                               /**< 滤波后压力，0.01 MPa */
    int32_t value;                                  /**< 当前工程量：0.01 MPa 或 0.01 t */
    int32_t raw;                                    /**< 本次采样的 ADC 原始值（日志用） */
    uint8_t decimals;                               /**< 显示小数位（APP_MEASURE_DECIMALS） */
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
* @brief  把 P1/P2 灵敏度换算成当前工程量下的阈值
* @param  sens  P1 或 P2 的原始值
* @param  param 参数工作副本
* @retval int32_t 阈值（0.01 MPa 或 0.01 t）；≤0 表示该检测通道关闭
*/
int32_t app_measure_sensitivity(int32_t sens, const dps_param_t *param);

/**
* @brief  取最近一次处理结果（日志线程用）
* @param  out 输出结果（非空）
* @retval 无
* @note   关中断整体拷贝，可在测量线程之外的线程调用；尚未处理过任何采样时为全 0、valid=false。
*/
void app_measure_snapshot(app_measure_t *out);

/**
* @brief  压力换算为重量
* @param  pressure 压力，0.01 MPa
* @param  param    参数工作副本（P10～P13）
* @retval int32_t  重量，0.01 t；参数不全或结果为负时返回 0
* @note   公式与常数见文件头；P10/P11/P12 任一为 0 视为未配置，返回 0。
*/
int32_t app_measure_pressure_to_weight(int32_t pressure, const dps_param_t *param);

#ifdef __cplusplus
}
#endif

#endif /* APP_MEASURE_H */
