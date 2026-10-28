/************************************************************************************************/
/**
* @file               sensor_hx710b.c
* @author             Digital Pressure Switch Project
* @brief              HX710B 传感器后端：把 hx710b.c 的位操作驱动适配到 sensor_ops_t。
*
**************************************************************************************************
* @attention
* 本文件只做接口转换，时序/增益/掉电逻辑全部留在 hx710b.c。
* 换用其它 ADC 时新增一个同形态的后端文件并在 main() 中传给 sensor_init() 即可，
* 业务层与标定菜单不需要改动。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "sensor.h"
#include "hx710b.h"

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  后端初始化
* @retval 0=成功
* @note   引脚配置与“SCK 先写低再切输出”的防毛刺顺序见 hx710b_init()。
*/
static int32_t sensor_hx710b_init(void)
{
    hx710b_init();
    return 0;
}

/**
* @brief  读一次原始值
* @param  raw        输出：24 位补码符号扩展值
* @param  timeout_ms 等待转换完成的超时（ms）
* @retval 0=成功，-1=超时/参数错误
* @note   固定使用 A 通道增益 128；若要换增益，只改这里的 next 参数，
*         并注意 hx710b_read_raw() 的“下一次转换”语义（切换后首帧仍是旧增益）。
*/
static int32_t sensor_hx710b_read(int32_t *raw, uint32_t timeout_ms)
{
    if (raw == RT_NULL)
    {
        return -1;
    }

    if (hx710b_read_raw(raw, HX710B_NEXT_A_GAIN128, timeout_ms) != HX710B_OK)
    {
        return -1;
    }

    return 0;
}

/*-------------------------------------------variables------------------------------------------*/
/** 内置 HX710B 后端操作表 */
const sensor_ops_t sensor_hx710b_ops =
{
    sensor_hx710b_init,
    sensor_hx710b_read
};
