/************************************************************************************************/
/**
* @file               sensor_temp.h
* @author             2088 Project
* @brief              PT100 温度采集：MCU 内部 12 位 ADC + 电阻分压 + IEC 60751 阻值表。
*
*                     硬件接法与参数集中在 dps_board.h 的“温度采集 PT100”一节：
*                       - 默认 PT100 接 GND、R_ref=1 kΩ 上拉到 VREF(VDDA)；
*                       - ADC 通道 ADC_IN3 / PA3，轮询方式，不使用中断/DMA；
*                       - 分压比直接换算电阻，不依赖 VDDA 的绝对电压（比值法）。
*
*                     换算链：
*                       ADC 码（8 点去极值均值）
*                         → R_pt = R_ref × code / (4095 − code)       （PT100 接 GND）
*                         → 查 PT100 阻值表（−50~200 °C，1 °C 步进）
*                         → 区间线性插值，输出 0.1 °C
*                         → sensor_set_temperature() 更新曲面模型的温度输入
*
*                     温度是慢变量：sensor_temp_update() 内部按 SENSOR_TEMP_PERIOD_MS
*                     限速，测量线程每 100 ms 调用一次也只有每秒真正采样一次。
*                     开路（code 接近满量程）、短路（code 接近 0）和超出表范围都判为无效，
*                     立即 sensor_set_temperature(0, false)；曲面模型 n>1 时改用标定温度范围
*                     的中心继续换算（读数保持有效、失去温补），不会回退三点。
*
**************************************************************************************************
* @attention
* 1. PT100 是铂热电阻（RTD），不是 NTC 热敏电阻；本文件按用户要求使用常用 PT100
*    （IEC 60751，α=0.00385）阻值表。若实物是 NTC，必须换表并重新确定分压参数。
* 2. 表内阻值单位为 0.01 Ω，−50 °C=80.31 Ω、0 °C=100.00 Ω、200 °C=175.86 Ω。
* 3. ADC 参考电压与分压上端必须同源（VDDA）；若分压接 5 V 而 ADC 参考 3.3 V，
*    比值法会引入固定误差。
* 4. 只有测量线程调用 sensor_temp_update()；sensor_get_temperature() 可在任意线程读取。
* 5. 简单分压 + 12 位 ADC 的绝对精度受偏移/增益限制，通常约 ±2~3 °C（R_ref=1 kΩ 时
*    1 LSB≈0.8 °C，手册 ADC 偏移最大 4 LSB）。用于压力温度补偿足够；高精度测温需
*    外部运放或专用 ADC，并做单点/多点温度校准。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef SENSOR_TEMP_H
#define SENSOR_TEMP_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <stdbool.h>

/*-------------------------------------------defines--------------------------------------------*/
#define SENSOR_TEMP_PERIOD_MS           (1000U)     /* 温度采样周期，慢变量无需更快 */
#define SENSOR_TEMP_SAMPLE_NUM          (8U)        /* 每次采样点数，排序后取中间 4 点均值 */
#define SENSOR_TEMP_ADC_GUARD           (10000U)    /* 单次转换等待循环上限，防止 ADC 异常时死等 */
#define SENSOR_TEMP_CAL_NUM             (8U)        /* ADC 自校准次数 */
#define SENSOR_TEMP_TABLE_MIN_C         (-50)       /* 阻值表起始温度，℃ */
#define SENSOR_TEMP_TABLE_MAX_C         (200)       /* 阻值表结束温度，℃ */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 PT100 温度采集：PA3 配为模拟输入、ADC 时钟/校准/通道配置
* @retval 无
* @note   在 main() 中 sensor_init() 之后调用（sensor_init 会清空温度状态）。
*         ADC 校准按厂商示例的顺序：先 enable→calibrate→disable，再按正常采样配置 enable。
*         校准内部有忙等（约 8 次转换、几十 µs），启动阶段可接受；IWDG 兜底。
*/
void sensor_temp_init(void);

/**
* @brief  采样一次 PT100 并更新传感器温度接口（内部按 SENSOR_TEMP_PERIOD_MS 限速）
* @retval true=本次温度有效，false=ADC 超时/开路/短路/超出阻值表范围
* @note   仅测量线程调用。未到采样周期时直接返回上一次结果，不访问 ADC。
*         无效时调用 sensor_set_temperature(0, false)，并清空温度滤波状态。
*/
bool sensor_temp_update(void);

#ifdef __cplusplus
}
#endif

#endif /* SENSOR_TEMP_H */
