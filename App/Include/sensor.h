/************************************************************************************************/
/**
* @file               sensor.h
* @author             2088 Project
* @brief              压力传感器抽象层：原始值 → 压力的统一入口与曲面模型换算。
*
*                     业务层只与本文件交互，不直接调用 jhm1400_*：
*                       - sensor_init()            绑定后端并初始化芯片（SENSOR_DEFAULT_OPS，
*                                                  固定为 JHM1400F，由 rtconfig.h 选择）；
*                       - sensor_read()            读一次原始值并换算压力（仅测量线程调用）；
*                       - sensor_get_last_raw()    取最近一次原始值，供 P97/P96 标定采样；
*                       - sensor_calibration_valid()  标定模型是否有效；
*                       - sensor_set_temperature() 温度输入，供曲面模型使用（由 sensor_temp.c 的 GX1832 采集更新）；
*
*                     压力换算统一走 sensor_cal.c 的多点/温度补偿曲面模型（DPS_USING_SENSOR_FIT=1
*                     为唯一配置）；模型无效时读数无效，设备呈“未标定”状态。
*                     n>1 的模型在温度失效时按标定温度范围的
*                     中心代入（读数失去温补但保持有效），温度超出标定范围时按端点温度换算。
*
*                     单读者约定：只有测量线程访问 SPI1/JHM1400F。菜单线程做标定时不发起新的
*                     总线操作，只读取 sensor_read() 维护的最近原始值快照，因此不需要互斥量。
*
**************************************************************************************************
* @attention
* 压力统一使用 kPa 整数（显示、Flash、换算一致；1 kPa = 0.001 MPa）。
* 面板显示单位/小数位由 Unt/dot 在 app_measure 层换算，标定页仍按 MPa 输入。
* 标定模型存放在 dps_param_t 末尾（cal_model_* / cal_p_* / cal_t_* / cal_c[][]），随菜单 End=SAVE 一起落盘。
* 模型有效性由 sensor_cal_model_is_valid() 判定，默认全 0 自然判为无效，此时 normal 显示 "----"。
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
#include "rtconfig.h"
#include "param.h"
#include "sensor_cal.h"

#if !DPS_USING_SENSOR_FIT
#error "DPS_USING_SENSOR_FIT 必须为 1：三点标定换算已删除，压力换算只走曲面模型"
#endif

/*-------------------------------------------defines--------------------------------------------*/
#define SENSOR_PRESSURE_MAX             (99990)             /* 99.99 MPa，内部单位 kPa */
#define SENSOR_CAL_MIN_SPAN             (1000)              /* 相邻标定点最小原始跨度 */

#define SENSOR_READY_TIMEOUT_MS         (500U)              /* 单次转换等待上限（JHM1400F 100ms 采样周期） */
#define SENSOR_RAW_STALE_MS             (1000U)             /* 原始值超过该时间未更新即视为无效 */
#define SENSOR_TEMP_STALE_MS            (5000U)             /* 温度超过该时间未更新即视为无效 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  传感器后端操作表
* @note   返回 0 表示成功，负数表示失败；实现方不要阻塞超过 timeout_ms。
*/
typedef struct
{
    const char *name;                                       /**< 后端名称，用于启动日志 */
    int32_t (*init)(void);                                  /**< 初始化芯片，0=成功 */
    int32_t (*read_raw)(int32_t *raw, uint32_t timeout_ms); /**< 读一次原始值，0=成功 */
    int32_t (*set_gain)(int32_t pga);                       /**< 运行期设增益（可为 NULL），0=成功 */
} sensor_ops_t;

/**
* @brief  一次采样的结果
*/
typedef struct
{
    int32_t raw;                                            /**< 原始值（JHM1400F：原始模式 24 位补码 / 校准模式 20 位 %FS 左移 4 位） */
    int32_t pressure;                                       /**< 压力，kPa（已减 PV 清零零点）；未标定时为 0 */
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
/* 压力 ADC 后端：新板只有 JHM1400F（硬件 SPI1） */
#if !DPS_SENSOR_JHM1400F
#error "DPS_SENSOR_JHM1400F must be 1 (only JHM1400F backend is built)"
#endif

/** 内置 JHM1400F 后端（sensor_jhm1400.c） */
extern const sensor_ops_t sensor_jhm1400_ops;

#define SENSOR_DEFAULT_OPS              (&sensor_jhm1400_ops)

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  绑定后端并初始化传感器
* @param  ops 后端操作表（通常传 SENSOR_DEFAULT_OPS）
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NOT_INIT（后端 init 失败）
* @note   必须在调度器启动后调用；后端 init 会配置 GPIO，应在板级 I/O 初始化之后。
*/
sensor_status_t sensor_init(const sensor_ops_t *ops);

/**
* @brief  读一次原始值并换算压力
* @param  value      输出：原始值、压力、标定状态
* @param  param      参数工作副本（提供曲面模型），通常传 param_get()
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
* @param  raw 输出：原始值（JHM1400F 驱动读数）
* @retval SENSOR_OK / SENSOR_ERR_NO_SAMPLE（未采样或超过 SENSOR_RAW_STALE_MS 未更新）
* @note   只读快照，不访问总线；可在菜单线程调用。
*         JHM1400F 后端无额外滑窗，标定点确认前等待 1~2 个采样周期即可。
*/
sensor_status_t sensor_get_last_raw(int32_t *raw);

/**
* @brief  取最近一次原始值及其更新节拍（标定稳定采集用）
* @param  raw  输出：原始值（JHM1400F 驱动读数）
* @param  tick 输出：该值更新时的系统节拍
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NO_SAMPLE
* @note   与 sensor_get_last_raw() 相同，但额外返回时间戳，供菜单线程判断
*         “SET 确认之后是否有新样本”以及连续稳定采样。
*/
sensor_status_t sensor_get_last_raw_with_tick(int32_t *raw, rt_tick_t *tick);

/**
* @brief  取最近一次换算压力（未减 PV 清零零点）
* @param  pressure 输出：压力，kPa
* @retval SENSOR_OK / SENSOR_ERR_PARAM / SENSOR_ERR_NO_SAMPLE（未标定、未采样或过期）
* @note   与 sensor_get_last_raw() 同一份样本、同一个 SENSOR_RAW_STALE_MS 窗口；
*         给 PV 清零（面板 / 485）用，口径为“当前压力，不再减旧零点”。
*         关中断快照，可在任意线程调用，不访问总线、不跑浮点换算。
*/
sensor_status_t sensor_get_last_pressure(int32_t *pressure);

/**
* @brief  更新当前传感器温度（由 sensor_temp.c 的 GX1832 驱动调用）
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
* @brief  判断标定模型是否可用
* @param  param 参数工作副本
* @retval true=已标定（模型有效），false=未标定
*/
bool sensor_calibration_valid(const dps_param_t *param);

#ifdef __cplusplus
}
#endif

#endif /* SENSOR_H */
