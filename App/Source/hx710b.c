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
*   2. 等待转换完成：默认由 PF1 下降沿 EXTI 释放信号量，读取线程用 rt_sem_take()
*      阻塞等待（保留超时，绝不永久阻塞）；HX710B_USING_DOUT_EXTI=0 时退回 1ms 轮询。
*   3. 读一次数据约 25 个脉冲 × 2us，远小于 60us 的掉电门限。
*   4. DOUT 在读取期间是数据线，24 位数据中的 1→0 会产生下降沿。因此读数据前后
*      必须关闭/重新打开 EXTI 下降沿触发，否则数据位会被误当成“转换完成”。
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

/*-------------------------------------------variables------------------------------------------*/
#if HX710B_USING_DOUT_EXTI
static struct rt_semaphore s_ready_sem;     /* 一次“转换完成”对应一个令牌 */
#endif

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
* @note   EXTI 模式下每次等待最多消费一个令牌：
*         - 引脚已低时用 rt_sem_trytake() 顺手清掉 ISR 放的令牌，避免稳态下
*           信号量计数随每次转换无界增长（初始化时可能尚无令牌，取不到也算就绪）；
*         - 陈旧令牌会让 take 立即返回但引脚仍为高，循环会继续等真正的下降沿；
*         - 超时必须保留：永久阻塞会让传感器失效时 idle 继续喂狗，IWDG 无法复位。
*/
static bool hx710b_wait_ready(uint32_t timeout_ms)
{
#if HX710B_USING_DOUT_EXTI
    rt_tick_t deadline;

    if (hx710b_is_ready())
    {
        (void)rt_sem_trytake(&s_ready_sem);
        return true;
    }

    if (timeout_ms == 0U)
    {
        return false;
    }

    deadline = rt_tick_get() + rt_tick_from_millisecond((rt_int32_t)timeout_ms);

    while (1)
    {
        rt_int32_t remain;

        if (hx710b_is_ready())
        {
            (void)rt_sem_trytake(&s_ready_sem);
            return true;
        }

        remain = (rt_int32_t)(deadline - rt_tick_get());
        if (remain <= 0)
        {
            return false;
        }

        if (rt_sem_take(&s_ready_sem, remain) != RT_EOK)
        {
            return false;
        }
    }
#else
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
#endif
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
#if HX710B_USING_DOUT_EXTI
    std_exti_init_t exti;
#endif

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

#if HX710B_USING_DOUT_EXTI
    /* 信号量必须先于 EXTI/NVIC 初始化，避免 ISR 访问未初始化对象 */
    (void)rt_sem_init(&s_ready_sem, "hx710b", 0, RT_IPC_FLAG_FIFO);

    std_exti_struct_init(&exti);
    exti.line_id = DPS_HX710B_DOUT_EXTI_LINE;
    exti.mode    = EXTI_MODE_INTERRUPT;
    exti.trigger = EXTI_TRIGGER_FALLING;
    exti.gpio_id = DPS_HX710B_DOUT_EXTI_PORT;

    /* 先清掉初始化前的残留边沿，再配置下降沿触发 */
    std_exti_clear_pending(exti.line_id);
    std_exti_init(&exti);

    /* 有意在此处配置 NVIC：hx710b_init() 由 main() -> sensor_init() 调用，
     * 早于测量线程启动；放在这里可让 sensor 抽象层继续隐藏 HX710B 细节。 */
    NVIC_SetPriority(DPS_HX710B_DOUT_EXTI_IRQn, NVIC_PRIO_3);
    NVIC_EnableIRQ(DPS_HX710B_DOUT_EXTI_IRQn);
#endif
}

#if HX710B_USING_DOUT_EXTI
/**
* @brief  DOUT 下降沿中断处理（由 EXTI0_1_IRQHandler 调用）
* @retval 无
* @note   ISR 里只清挂起位并释放“转换完成”令牌，不读数据、不延时。
*         读取期间下降沿触发已被 hx710b_read_raw() 关闭，不会收到数据位翻转。
*/
void hx710b_dout_falling_isr(void)
{
    std_exti_clear_pending(DPS_HX710B_DOUT_EXTI_LINE);
    (void)rt_sem_release(&s_ready_sem);
}
#endif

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

#if HX710B_USING_DOUT_EXTI
    /* 读取期间 DOUT 变成数据线，1→0 会产生下降沿；先关触发，避免假令牌 */
    std_exti_falling_trigger_disable(DPS_HX710B_DOUT_EXTI_LINE);
#endif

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

#if HX710B_USING_DOUT_EXTI
    /* 清掉读取期间可能残留的挂起位，再恢复下降沿触发 */
    std_exti_clear_pending(DPS_HX710B_DOUT_EXTI_LINE);
    std_exti_falling_trigger_enable(DPS_HX710B_DOUT_EXTI_LINE);
#endif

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
