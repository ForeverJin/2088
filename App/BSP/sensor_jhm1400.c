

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
