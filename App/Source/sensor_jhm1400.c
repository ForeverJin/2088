/************************************************************************************************/
/**
* @file               sensor_jhm1400.c
* @author             2088 Project
* @brief              JHM1400F 传感器后端：把 jhm1400.c 的硬件 SPI1 驱动适配到 sensor_ops_t。
*
*                     读取的数据形态（由 rtconfig.h 的 DPS_JHM1400_USE_CAL 选择）：
*                       - 原始模式（默认）：0xAD 的 24 位补码电桥值，直接进入 sensor.c 的
*                         曲面标定与 PV 清零零点一致；
*                       - 校准模式：0xAC 的 20 位 %FS 电桥值左移 4 位作为原始码，使用芯片
*                         OTP 中已经写好的校准参数，仍需在 JHM 板上重新执行 P97/P96 标定
*                         （本工程的标定是针对具体传感器与 ADC 刻度做的）。
*
*                     不做额外滑窗滤波：JHM 在 OSR=128 时噪声很小，且
*                     app_measure.c 的 P17 一阶低通与 app_cal.c 的 5 样本稳定判定
*                    （极差 ≤ 5000 计数）已经覆盖采集端的毛刺。
*
* @attention
* 单读者约定：只有测量线程访问 SPI1 总线；标定菜单只读 sensor 层的最近原始值
* 快照。温度仍由 sensor_temp.c 的 GX1832 提供，JHM 内部温度未校准，不接入本层。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "rtconfig.h"
#include "sensor.h"
#include "jhm1400.h"

#if DPS_SENSOR_JHM1400F

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  后端初始化
* @retval 0=成功，-1=失败
* @note   jhm1400_init() 内部完成引脚配置、CMD 切换、OSR/AFE 配置与首帧丢弃。
*/
static int32_t sensor_jhm1400_init(void)
{
    if (jhm1400_init(JHM1400_INIT_TIMEOUT_MS) != JHM1400_OK)
    {
        return -1;
    }

    return 0;
}

/**
* @brief  读一次原始值
* @param  raw        输出：原始电桥值（原始模式为 24 位补码；校准模式为 20 位 %FS 左移 4 位）
* @param  timeout_ms 等待转换完成的超时（ms）
* @retval 0=成功，-1=失败
*/
static int32_t sensor_jhm1400_read(int32_t *raw, uint32_t timeout_ms)
{
    if (raw == RT_NULL)
    {
        return -1;
    }

    if (jhm1400_read_raw(raw, timeout_ms) != JHM1400_OK)
    {
        return -1;
    }

    return 0;
}

/**
* @brief  运行期设置 PGA 增益
* @param  pga 目标总增益 1~128
* @retval 0=成功，-1=失败
*/
static int32_t sensor_jhm1400_set_gain(int32_t pga)
{
    if (pga < 1)
    {
        pga = 1;
    }
    if (pga > 128)
    {
        pga = 128;
    }

    if (jhm1400_set_gain((uint8_t)pga, JHM1400_INIT_TIMEOUT_MS) != JHM1400_OK)
    {
        return -1;
    }

    return 0;
}

/*-------------------------------------------functions------------------------------------------*/
/** 内置 JHM1400F 后端操作表 */
const sensor_ops_t sensor_jhm1400_ops =
{
    "jhm1400f",
    sensor_jhm1400_init,
    sensor_jhm1400_read,
    sensor_jhm1400_set_gain
};

#endif /* DPS_SENSOR_JHM1400F */
