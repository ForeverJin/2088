/************************************************************************************************/
/**
* @file               sensor_temp.h
* @author             2088 Project
* @brief              GX1832 单总线温度采集（PA3），更新 sensor 层的温度输入。
*
*                     硬件接法与参数集中在 dps_board.h 的“温度采集 GX1832”一节：
*                       - U6 GX1832 的 DIO 接 PA3，开漏单总线（驱动开内部上拉），R23 10k 上拉到 VCC_3.3V；
*                       - 协议与 DS18B20 兼容，12 位分辨率 0.0625 °C，转换最长 750 ms。
*
*                     非阻塞状态机（sensor_temp_update 由测量线程每 100 ms 调用一次）：
*                       1. 没有转换在进行 -> gx1832_start_convert()，记录发起时刻；
*                       2. 距发起 ≥ GX1832_CONV_MS -> gx1832_read_temp() 读回，
*                          成功做一阶 IIR（旧值 3/4 + 新值 1/4）后写入 sensor 层；
*                       3. 失败（无应答/CRC 错/超范围）立即 sensor_set_temperature(0,false)。
*                     自然形成约 1 s 一次的温度更新，不会在测量线程里阻塞 750 ms。
*
**************************************************************************************************
* @attention
* 1. 只有测量线程调用 sensor_temp_update()；sensor_get_temperature() 可在任意线程读取。
* 2. 若 U6 的 VCC_3V3 与全板 VCC_3.3V 未连通（原理图说明 12.1），会一直判无效。
* 3. 温度是慢变量，GX1832 的 ±0.5 °C 精度足够压力温度补偿；更高精度需外部校准。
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

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 GX1832 温度采集（PA3 开漏输出）
* @retval 无
* @note   在 main() 中 sensor_init() 之后调用（sensor_init 会清空温度状态）。
*/
void sensor_temp_init(void);

/**
* @brief  推进温度采集状态机并更新传感器温度接口（推荐每 100 ms 调用一次）
* @retval true=当前温度有效，false=尚未读到有效值/传感器故障
* @note   仅测量线程调用。内部按“发起转换 -> 等待 800 ms -> 读回”的非阻塞流程，
*         不会阻塞调用者。
*/
bool sensor_temp_update(void);

#ifdef __cplusplus
}
#endif

#endif /* SENSOR_TEMP_H */
