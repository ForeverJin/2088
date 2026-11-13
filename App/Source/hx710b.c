/************************************************************************************************/
/**
* @file               hx710b.c
* @author             Digital Pressure Switch Project
* @brief              HX710B 24 位压力 ADC 位操作驱动实现。
*
**************************************************************************************************
* @attention
* 时序实现要点：
*   1. 不使用 std_delayus()/std_delayms()：它们直接改写 SysTick 装载值，会破坏
*      RT-Thread 的 1ms 节拍（进而影响调度与 IWDG 喂狗）。这里改用 board.c 提供的
*      rt_hw_us_delay()（NOP 循环），只用于 SCK 的亚微秒级电平保持。
*   2. 等待转换完成用 rt_thread_mdelay(1) + 超时判断，不裸自旋，保证 idle 线程能喂狗。
*   3. 读一次数据约 25 个脉冲 × 2us，远小于 60us 的掉电门限。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <rthw.h>
#include "hx710b.h"

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  DOUT 是否已经输出低电平（一次转换完成）
* @retval true=就绪，false=转换中
*/
bool hx710b_is_ready(void)
{
    return !std_gpio_get_input_pin(DPS_HX710B_DOUT_PORT, DPS_HX710B_DOUT_PIN);
}

/**
* @brief  等待数据就绪
* @param  timeout_ms 超时时间（ms），0 表示只查询一次
* @retval true=就绪，false=超时
*/
static bool hx710b_wait_ready(uint32_t timeout_ms)
{
    rt_tick_t start;
    rt_tick_t timeout_ticks;

    if (hx710b_is_ready())
    {
        return true;
    }

    if (timeout_ms == 0U)
    {
        return false;
    }

    start = rt_tick_get();
    timeout_ticks = rt_tick_from_millisecond((rt_int32_t)timeout_ms);

    while (!hx710b_is_ready())
    {
        if ((rt_tick_t)(rt_tick_get() - start) >= timeout_ticks)
        {
            return false;
        }

        rt_thread_mdelay(1);
    }

    return true;
}

/**
* @brief  产生一个 SCK 脉冲并采样 DOUT
* @param  sample true=在本脉冲采样数据位，false=只发时钟
* @retval 采样到的数据位（sample=false 时恒为 0）
* @note   时序与量产参考工程（参考/Core/Src/HX710B.c）一致：SCK 拉高后数据移位，
*         拉低后再采样，此时 DOUT 已稳定。半周期仍用 rt_hw_us_delay()。
*/
static uint32_t hx710b_clock_pulse(bool sample)
{
    uint32_t bit = 0U;

    std_gpio_set_pin(DPS_HX710B_SCK_PORT, DPS_HX710B_SCK_PIN);
    rt_hw_us_delay(HX710B_SCK_HALF_US);

    std_gpio_reset_pin(DPS_HX710B_SCK_PORT, DPS_HX710B_SCK_PIN);
    rt_hw_us_delay(HX710B_SCK_HALF_US);

    if (sample)
    {
        bit = std_gpio_get_input_pin(DPS_HX710B_DOUT_PORT, DPS_HX710B_DOUT_PIN) ? 1U : 0U;
    }

    return bit;
}

/**
* @brief  HX710B 初始化
* @retval 无
* @note   SCK 先输出低电平（芯片正常工作、不进入掉电），DOUT 配置为无上下拉的输入
*         （外部 5.1k 上拉到 5V）。初始化不产生 SCK 脉冲，不会改变芯片状态。
*/
void hx710b_init(void)
{
    std_gpio_init_t init;

    std_rcc_gpio_clk_enable(DPS_GPIOF_CLK);

    /* SCK：先写低再切推挽输出，避免上电毛刺被当成时钟 */
    std_gpio_reset_pin(DPS_HX710B_SCK_PORT, DPS_HX710B_SCK_PIN);

    std_gpio_struct_init(&init);
    init.pin = DPS_HX710B_SCK_PIN;
    init.mode = GPIO_MODE_OUTPUT;
    init.pull = GPIO_NOPULL;
    init.output_type = GPIO_OUTPUT_PUSHPULL;
    std_gpio_init(DPS_HX710B_SCK_PORT, &init);

    /* DOUT：输入，外部有上拉，内部不再开上下拉 */
    std_gpio_struct_init(&init);
    init.pin = DPS_HX710B_DOUT_PIN;
    init.mode = GPIO_MODE_INPUT;
    init.pull = GPIO_NOPULL;
    std_gpio_init(DPS_HX710B_DOUT_PORT, &init);
}

/**
* @brief  读取一次原始转换值
* @param  raw        输出：24 位补码符号扩展后的原始值
* @param  next       本次读取后为"下一次转换"选择的通道/增益
* @param  timeout_ms 等待就绪的超时时间（ms），0 = 不等待（非阻塞轮询）
* @retval HX710B_OK 成功；HX710B_ERR_PARAM 参数错误；HX710B_ERR_TIMEOUT 未就绪
* @note   返回的 raw 属于"本次"转换；next 只影响下一次转换，因此改增益后第一次读到的
*         仍是旧增益的结果，业务侧应在切换后丢弃一次读数。
*/
int32_t hx710b_read_raw(int32_t *raw, hx710b_next_t next, uint32_t timeout_ms)
{
    uint32_t value = 0U;
    uint8_t i;
    uint8_t extra;

    if (raw == RT_NULL)
    {
        return HX710B_ERR_PARAM;
    }

    if ((next != HX710B_NEXT_A_GAIN128) &&
        (next != HX710B_NEXT_B_GAIN32) &&
        (next != HX710B_NEXT_A_GAIN64))
    {
        return HX710B_ERR_PARAM;
    }

    if (!hx710b_wait_ready(timeout_ms))
    {
        return HX710B_ERR_TIMEOUT;
    }

    /* 24 位数据，MSB 在前 */
    for (i = 0U; i < 24U; i++)
    {
        value = (value << 1) | hx710b_clock_pulse(true);
    }

    /* 附加脉冲选择下一次转换的通道/增益，同时把 DOUT 拉回高电平 */
    extra = (uint8_t)next;
    for (i = 0U; i < extra; i++)
    {
        (void)hx710b_clock_pulse(false);
    }

    /* 24 位补码符号扩展到 32 位 */
    if ((value & 0x00800000UL) != 0U)
    {
        value |= 0xFF000000UL;
    }

    *raw = (int32_t)value;

    return HX710B_OK;
}

/**
* @brief  芯片进入掉电模式（SCK 保持高电平）
* @retval 无
* @note   文档要求 SCK 连续为高 >60us 才进入掉电，这里保持 100us 并停在低功耗状态。
*         调用后必须 hx710b_power_up() 才能继续转换。
*/
void hx710b_power_down(void)
{
    std_gpio_set_pin(DPS_HX710B_SCK_PORT, DPS_HX710B_SCK_PIN);
    rt_hw_us_delay(100U);
}

/**
* @brief  退出掉电模式，芯片重新开始一次转换
* @retval 无
* @note   SCK 拉低即唤醒，随后约 100~400ms 才有第一次数据就绪。
*/
void hx710b_power_up(void)
{
    std_gpio_reset_pin(DPS_HX710B_SCK_PORT, DPS_HX710B_SCK_PIN);
}
