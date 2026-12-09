/************************************************************************************************/
/**
* @file               sensor_cs1237.c
* @author             2088 Project
* @brief              CS1237 传感器后端：把 cs1237.c 的位操作驱动适配到 sensor_ops_t。
*
*                     原始码处理沿用原 HX710B 后端的滑窗滤波策略：
*                       1. 24 位原码直接使用，不做任何移位；
*                       2. 开机预热：丢弃前 3 次转换，避免首帧不稳定值进入测量；
*                       3. 10 点滑窗滤波：排序后去掉 3 个最大、3 个最小，取中间 4 点均值；
*                          连续 2 个同向超阈值（10240）样本判为真实阶跃，整窗直通跟随，
*                          单个毛刺由去极值剔除。读失败时窗口保持不变。
*
*                     CS1237 的 24 位输出均为有效数据（无 HX710B 那样的全 1 错误码），
*                     因此后端不做原始码窗口剔除；断线/超量程由标定换算与报警层处理。
*
**************************************************************************************************
* @attention
* 本文件只做接口转换与原始码处理，时序/就绪等待全部留在 cs1237.c。
* 滤波状态只由测量线程（唯一读者）访问，不需要互斥。
* P99/P97 标定读取的 sensor_get_last_raw() 也是滤波后的原始码，
* 因此标定确认前应等待约 1 s 让滑动窗口收敛。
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
#include "cs1237.h"

#if DPS_SENSOR_CS1237

/*-------------------------------------------defines--------------------------------------------*/
/* 上电丢弃若干次成功转换再开始测量（CS1237 10Hz 时约 300ms） */
#define CS1237_PREHEAT_SAMPLES          (3U)

/* 滑窗滤波参数 */
#define CS1237_FILTER_WINDOW            (10U)       /* 滑动窗口点数 */
#define CS1237_FILTER_DISCARD           (3U)        /* 两端各丢弃的点数 */
#define CS1237_FILTER_JUMP              (10240L)    /* 阶跃判定阈值（24 位原码） */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  原始码滑窗滤波状态
*/
typedef struct
{
    int32_t window[CS1237_FILTER_WINDOW];   /* 滑动窗口 */
    uint8_t index;                          /* 下一个写入位置 */
    uint8_t full;                           /* 窗口是否已满 */
    int32_t last_filtered;                  /* 最近一次滤波输出 */
    uint8_t jump_pending;                   /* 已见到首个越阈值样本 */
    int8_t  jump_dir;                       /* 首个越阈值样本的偏离方向 */
} cs1237_filter_t;

/*-------------------------------------------variables------------------------------------------*/
static cs1237_filter_t s_filter;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  清空滤波状态
* @retval 无
*/
static void cs1237_filter_reset(void)
{
    uint8_t i;

    for (i = 0U; i < (uint8_t)CS1237_FILTER_WINDOW; i++)
    {
        s_filter.window[i] = 0;
    }

    s_filter.index = 0U;
    s_filter.full = 0U;
    s_filter.last_filtered = 0;
    s_filter.jump_pending = 0U;
    s_filter.jump_dir = 0;
}

/**
* @brief  插入排序（10 点以内，比 qsort 代码更小且无库依赖）
* @param  values 待排序数组
* @param  count  元素个数
* @retval 无
*/
static void cs1237_filter_sort(int32_t *values, uint8_t count)
{
    uint8_t i;
    uint8_t j;
    int32_t key;

    for (i = 1U; i < count; i++)
    {
        key = values[i];
        j = i;

        while ((j > 0U) && (values[j - 1U] > key))
        {
            values[j] = values[j - 1U];
            j--;
        }

        values[j] = key;
    }
}

/**
* @brief  原始码滑窗滤波
* @param  new_value 本次成功读取的 24 位原始码
* @retval int32_t 滤波后的原始码
* @note   窗口未满或点数不足 7 时直接输出新值；满窗后去 3 大 3 小取中间 4 点均值。
*/
static int32_t cs1237_filter_apply(int32_t new_value)
{
    int32_t sorted[CS1237_FILTER_WINDOW];
    int32_t sum = 0;
    int32_t diff;
    uint8_t count;
    uint8_t i;

    /* 阶跃快速通道：连续两个同向超阈值样本才跟随，单点毛刺交给去极值剔除 */
    if (s_filter.full != 0U)
    {
        diff = new_value - s_filter.last_filtered;

        if ((diff > CS1237_FILTER_JUMP) || (diff < -CS1237_FILTER_JUMP))
        {
            if ((s_filter.jump_pending != 0U) &&
                (((diff > 0) && (s_filter.jump_dir > 0)) ||
                 ((diff < 0) && (s_filter.jump_dir < 0))))
            {
                /* 连续第二个同向越阈值样本：确认阶跃，整窗重置为新值 */
                for (i = 0U; i < (uint8_t)CS1237_FILTER_WINDOW; i++)
                {
                    s_filter.window[i] = new_value;
                }

                s_filter.index = 0U;
                s_filter.full = 1U;
                s_filter.last_filtered = new_value;
                s_filter.jump_pending = 0U;
                s_filter.jump_dir = 0;

                return new_value;
            }

            /* 首个（或反向）越阈值样本：暂记方向，样本照常进窗口 */
            s_filter.jump_pending = 1U;
            s_filter.jump_dir = (int8_t)((diff > 0) ? 1 : -1);
        }
        else
        {
            s_filter.jump_pending = 0U;     /* 回到阈值内，撤销突变确认 */
        }
    }

    s_filter.window[s_filter.index] = new_value;
    s_filter.index = (uint8_t)((s_filter.index + 1U) % CS1237_FILTER_WINDOW);

    if (s_filter.index == 0U)
    {
        s_filter.full = 1U;
    }

    count = (s_filter.full != 0U) ? (uint8_t)CS1237_FILTER_WINDOW : s_filter.index;

    for (i = 0U; i < count; i++)
    {
        sorted[i] = s_filter.window[i];
    }

    cs1237_filter_sort(sorted, count);

    if (count > (uint8_t)(2U * CS1237_FILTER_DISCARD))
    {
        for (i = (uint8_t)CS1237_FILTER_DISCARD; i < (uint8_t)(count - CS1237_FILTER_DISCARD); i++)
        {
            sum += sorted[i];
        }

        s_filter.last_filtered = sum / (int32_t)(count - (2U * CS1237_FILTER_DISCARD));
    }
    else
    {
        /* 数据不足：直接跟随新值 */
        s_filter.last_filtered = new_value;
    }

    return s_filter.last_filtered;
}

/**
* @brief  后端初始化
* @retval 0=成功
* @note   引脚配置与“SCLK 先写低再切输出”的防毛刺顺序见 cs1237_init()。
*         随后丢弃 CS1237_PREHEAT_SAMPLES 次转换做上电预热，
*         每次等待最长 CS1237_READY_TIMEOUT_MS，失败也继续，等待用 mdelay 让出 CPU。
*/
static int32_t sensor_cs1237_init(void)
{
    int32_t discard;
    uint8_t i;

    cs1237_init();
    cs1237_filter_reset();

    for (i = 0U; i < (uint8_t)CS1237_PREHEAT_SAMPLES; i++)
    {
        (void)cs1237_read_raw(&discard, CS1237_READY_TIMEOUT_MS);
    }

    cs1237_filter_reset();

    return 0;
}

/**
* @brief  读一次原始值
* @param  raw        输出：滤波后的 24 位补码符号扩展值
* @param  timeout_ms 等待转换完成的超时（ms）
* @retval 0=成功，-1=超时/参数错误
*/
static int32_t sensor_cs1237_read(int32_t *raw, uint32_t timeout_ms)
{
    int32_t sample;

    if (raw == RT_NULL)
    {
        return -1;
    }

    if (cs1237_read_raw(&sample, timeout_ms) != CS1237_OK)
    {
        return -1;
    }

    *raw = cs1237_filter_apply(sample);

    return 0;
}

/*-------------------------------------------functions------------------------------------------*/
/** 内置 CS1237 后端操作表 */
const sensor_ops_t sensor_cs1237_ops =
{
    "cs1237",
    sensor_cs1237_init,
    sensor_cs1237_read
};

#endif /* DPS_SENSOR_CS1237 */
