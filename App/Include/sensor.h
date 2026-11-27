/************************************************************************************************/
/**
* @file               sensor.h
* @author             2088 Project
* @brief              压力传感器抽象层：原始值 → 压力的统一入口与三点标定换算。
*
*                     业务层只与本文件交互，不直接调用 cs1237_*：
*                       - sensor_init()            绑定后端并初始化芯片；
*                       - sensor_read()            读一次原始值并换算压力（仅测量线程调用）；
*                       - sensor_get_last_raw()    取最近一次原始值，供 P99/P97 标定采样；
*                       - sensor_calibration_valid() / sensor_raw_to_pressure()
*                                                  标定有效性与换算（三点分段线性，或曲面模型）；
*                       - sensor_set_temperature() 温度输入，供曲面模型使用（由 sensor_temp.c 的 PT100 采集更新）；
*
*                     DPS_USING_SENSOR_FIT=1 时优先使用 sensor_cal.c 的多点/温度补偿曲面模型，
*                     模型无效时回退三点分段线性；n>1 的模型在温度失效时按标定温度范围的
*                     中心代入（读数失去温补但保持有效），温度超出标定范围时按端点温度换算。
*                     =0 时行为与旧版完全一致。
*
*                     单读者约定：只有测量线程访问 CS1237 总线。菜单线程做标定时不发起新的
*                     总线操作，只读取 sensor_read() 维护的最近原始值快照，因此不需要互斥量。
*
**************************************************************************************************
* @attention
* 压力统一使用 0.01 MPa 整数（显示、Flash、换算一致）。
* 标定数据存放在 dps_param_t 末尾（cal_raw[] / cal_pressure[]），随 P8/自动保存一起落盘。
* 有效性由“原始值单调 + 压力严格递增 + 相邻原始跨度 ≥ SENSOR_CAL_MIN_SPAN”推导，
* 默认全 0 自然判为无效，此时 normal 显示 "----"。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef SENSOR_H
#define SENSOR_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "param.h"
#include "sensor_cal.h"

/*-------------------------------------------defines--------------------------------------------*/
#define SENSOR_CAL_POINTS               (PARAM_CAL_POINTS)  /* 标定点数，与参数结构共用 */
#define SENSOR_PRESSURE_DECIMALS        (2U)                /* 压力显示 2 位小数（0.01 MPa） */
#define SENSOR_PRESSURE_MAX             (9999)              /* 99.99 MPa，4 位数值上限 */
#define SENSOR_CAL_MIN_SPAN             (1000)              /* 相邻标定点最小原始跨度 */

#define SENSOR_READY_TIMEOUT_MS         (500U)              /* 单次转换等待上限（CS1237 10Hz 首帧约 302ms） */
#define SENSOR_RAW_STALE_MS             (1000U)             /* 原始值超过该时间未更新即视为无效 */
#define SENSOR_TEMP_STALE_MS            (5000U)             /* 温度超过该时间未更新即视为无效 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  传感器后端操作表
* @note   返回 0 表示成功，负数表示失败；实现方不要阻塞超过 timeout_ms。
*/
typedef struct
{
    int32_t (*init)(void);                                  /**< 初始化芯片，0=成功 */
    int32_t (*read_raw)(int32_t *raw, uint32_t timeout_ms); /**< 读一次原始值，0=成功 */
} sensor_ops_t;

/**
* @brief  一次采样的结果
*/
typedef struct
{
    int32_t raw;                                            /**< 原始值（24 位补码符号扩展；CS1237 后端已滤波） */
    int32_t pressure;                                       /**< 压力，0.01 MPa（已减 P98 零点）；未标定时为 0 */
    bool    calibrated;                                     /**< 标定有效且已换算 */
    bool    saturated;                                      /**< 超出标定范围（压力/温度）已外推或限幅；或温补模型因温度失效降级 */
} sensor_value_t;

/**
* @brief  返回码
*/
typedef enum
{
    SENSOR_OK               = 0,
    SENSOR_ERR_PARAM        = -1,                           /**< 参数为空 */
    SENSOR_ERR_TIMEOUT      = -2,                           /**< 后端读超时/失败 */
    SENSOR_ERR_NO_SAMPLE    = -3,                           /**< 尚无采样或快照已过期 */
    SENSOR_ERR_NOT_INIT     = -4                            /**< 未调用 sensor_init */
} sensor_status_t;

/*-------------------------------------------variables------------------------------------------*/
/** 内置 CS1237 后端（sensor_cs1237.c） */
extern const sensor_ops_t sensor_cs1237_ops;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  绑定后端并初始化传感器
* @param  ops 后端操作表（通常传 &sensor_cs1237_ops）
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NOT_INIT（后端 init 失败）
* @note   必须在调度器启动后调用；后端 init 会配置 GPIO，应在板级 I/O 初始化之后。
*/
sensor_status_t sensor_init(const sensor_ops_t *ops);

/**
* @brief  读一次原始值并换算压力
* @param  value      输出：原始值、压力、标定状态
* @param  param      参数工作副本（提供三点标定数据），通常传 param_get()
* @param  timeout_ms 等待转换完成的超时（ms）
* @retval SENSOR_OK            读取成功（calibrated=false 表示尚未标定）
* @retval SENSOR_ERR_TIMEOUT   后端超时/失败
* @retval SENSOR_ERR_PARAM     指针为空
* @retval SENSOR_ERR_NOT_INIT  未初始化
* @note   仅测量线程调用；内部会把原始值缓存为“最近值”供标定使用。
*/
sensor_status_t sensor_read(sensor_value_t *value, const dps_param_t *param, uint32_t timeout_ms);

/**
* @brief  取最近一次原始值（标定采样用）
* @param  raw 输出：原始值（CS1237 后端返回的是滑窗滤波后的值）
* @retval SENSOR_OK / SENSOR_ERR_NO_SAMPLE（未采样或超过 SENSOR_RAW_STALE_MS 未更新）
* @note   只读快照，不访问总线；可在菜单线程调用。
*         因后端带 10 点滑窗滤波，标定点确认前应等待约 1 s 让窗口收敛到实际压力。
*/
sensor_status_t sensor_get_last_raw(int32_t *raw);

/**
* @brief  取最近一次原始值及其更新节拍（标定稳定采集用）
* @param  raw  输出：原始值（CS1237 后端返回的是滑窗滤波后的值）
* @param  tick 输出：该值更新时的系统节拍
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NO_SAMPLE
* @note   与 sensor_get_last_raw() 相同，但额外返回时间戳，供菜单线程判断
*         “SET 确认之后是否有新样本”以及连续稳定采样。
*/
sensor_status_t sensor_get_last_raw_with_tick(int32_t *raw, rt_tick_t *tick);

/**
* @brief  更新当前传感器温度（由 sensor_temp.c 的 PT100 驱动调用）
* @param  t_01c 温度，0.1 ℃
* @param  valid true=本次值有效；false=传感器故障
* @retval 无
* @note   任意线程可调用；内部关中断更新。超过 SENSOR_TEMP_STALE_MS 未更新视为无效。
*/
void sensor_set_temperature(int32_t t_01c, bool valid);

/**
* @brief  取当前传感器温度
* @param  t_01c 输出：温度，0.1 ℃
* @retval true=有效；false=无效或超时
*/
bool sensor_get_temperature(int32_t *t_01c);

/**
* @brief  取当前传感器温度及其更新节拍（标定稳定采集用）
* @param  t_01c 输出：温度，0.1 ℃
* @param  tick  输出：该值更新时的系统节拍
* @retval true=有效；false=无效或超时
* @note   与 sensor_get_temperature() 相同，但额外返回时间戳，供标定接口层判别
*         “是否出现了新样本”以及连续稳定采样。
*/
bool sensor_get_temperature_with_tick(int32_t *t_01c, rt_tick_t *tick);

#if DPS_USING_SENSOR_FIT
/**
* @brief  从参数工作副本加载曲面模型（关中断快照）
* @param  param 参数工作副本
* @param  model 输出：模型
* @retval 无
*/
void sensor_cal_model_load(const dps_param_t *param, sensor_cal_model_t *model);

/**
* @brief  把曲面模型写入参数工作副本（关中断写入，不落 Flash）
* @param  param 参数工作副本
* @param  model 模型
* @retval 无
* @note   写入后需调用 param_save() 持久化（同步阻塞，须在非中断上下文）。
*/
void sensor_cal_model_store(dps_param_t *param, const sensor_cal_model_t *model);
#endif

/**
* @brief  判断三点标定数据是否可用
* @param  param 参数工作副本
* @retval true=可用，false=未标定/数据不合法
*/
bool sensor_calibration_valid(const dps_param_t *param);

/**
* @brief  直接校验三点标定数组（菜单在写回参数前使用）
* @param  raw      三点原始值
* @param  pressure 三点压力，0.01 MPa
* @retval true=可用
*/
bool sensor_calibration_valid_arrays(const int32_t raw[SENSOR_CAL_POINTS],
                                     const int32_t pressure[SENSOR_CAL_POINTS]);

/**
* @brief  按三点标定把原始值换算为压力（分段线性，范围外按最近段斜率外推）
* @param  raw        原始值
* @param  param      参数工作副本
* @param  calibrated 输出：标定是否有效（可为 NULL）
* @param  saturated  输出：原始值是否超出三点标定跨度（已外推，可为 NULL）
* @retval int32_t    压力，0.01 MPa；标定无效时返回 0
* @note   本函数不减去 P98 零点；sensor_read() 才做零点平移。菜单 P98 采集零点时
*         直接用本函数取得未平移的当前压力。
*/
int32_t sensor_raw_to_pressure(int32_t raw, const dps_param_t *param,
                               bool *calibrated, bool *saturated);

#ifdef __cplusplus
}
#endif

#endif /* SENSOR_H */
