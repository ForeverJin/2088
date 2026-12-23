/************************************************************************************************/
/**
* @file               cs1237.c
* @author             2088 Project
* @brief              CS1237 24 位压力 ADC 位操作驱动实现。
*
**************************************************************************************************
* @attention
* 读周期（规格书 2.6.4~2.6.6）：
*   DRDY/DOUT 低 -> 24 个 SCLK 读出 24 位补码（上升沿移位）-> 25/26 读寄存器写状态
*   -> 27 个 SCLK 把 DOUT 拉高，结束本次转换的读取。
*
* 等待就绪默认走 PF1 下降沿 EXTI + 信号量；读取线程用 rt_sem_take() 阻塞等待，
* 超时保留：永久阻塞会让传感器失效时 idle 继续喂狗，IWDG 无法复位。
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
#include "cs1237.h"

#if DPS_SENSOR_CS1237

/*-------------------------------------------variables------------------------------------------*/
#if CS1237_USING_DOUT_EXTI
static struct rt_semaphore s_ready_sem;     /* 一次“转换完成”对应一个令牌 */
#endif

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  DOUT 是否已经输出低电平（一次转换完成）
* @retval true=就绪，false=转换中
*/
bool cs1237_is_ready(void)
{
    return !std_gpio_get_input_pin(DPS_CS1237_DOUT_PORT, DPS_CS1237_DOUT_PIN);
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
static bool cs1237_wait_ready(uint32_t timeout_ms)
{
#if CS1237_USING_DOUT_EXTI
    rt_tick_t deadline;

    if (cs1237_is_ready())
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

        if (cs1237_is_ready())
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

    if (cs1237_is_ready())
    {
        return true;
    }

    if (timeout_ms == 0U)
    {
        return false;
    }

    start = rt_tick_get();
    timeout_ticks = rt_tick_from_millisecond((rt_int32_t)timeout_ms);

    while (!cs1237_is_ready())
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
* @brief  产生一个 SCLK 脉冲，可在高电平期间采样 DOUT
* @param  sample true=在本脉冲采样数据位，false=只发时钟
* @retval 采样到的数据位（sample=false 时恒为 0）
* @note   CS1237 在 SCLK 上升沿移位输出，数据在上升沿后 t6（typ 455ns）有效，
*         因此拉高并保持 CS1237_SCLK_HALF_US 后再采样。
*/
static uint32_t cs1237_clock_pulse(bool sample)
{
    uint32_t bit = 0U;

    std_gpio_set_pin(DPS_CS1237_SCLK_PORT, DPS_CS1237_SCLK_PIN);
    rt_hw_us_delay(CS1237_SCLK_HALF_US);

    if (sample)
    {
        bit = std_gpio_get_input_pin(DPS_CS1237_DOUT_PORT, DPS_CS1237_DOUT_PIN) ? 1U : 0U;
    }

    std_gpio_reset_pin(DPS_CS1237_SCLK_PORT, DPS_CS1237_SCLK_PIN);
    rt_hw_us_delay(CS1237_SCLK_HALF_US);

    return bit;
}

/**
* @brief  CS1237 初始化
* @retval 无
* @note   SCLK 先输出低电平（正常工作、不进入掉电），DOUT 配置为上拉输入。
*         初始化不产生 SCLK 脉冲，不改变芯片状态；芯片保持 POR 默认配置
*         （PGA=128、10 Hz、通道 A）。
*/
void cs1237_init(void)
{
    std_gpio_init_t init;
#if CS1237_USING_DOUT_EXTI
    std_exti_init_t exti;
#endif

    std_rcc_gpio_clk_enable(DPS_GPIOF_CLK);

    /* SCLK：先写低再切推挽输出，避免上电毛刺被当成时钟 */
    std_gpio_reset_pin(DPS_CS1237_SCLK_PORT, DPS_CS1237_SCLK_PIN);

    std_gpio_struct_init(&init);
    init.pin = DPS_CS1237_SCLK_PIN;
    init.mode = GPIO_MODE_OUTPUT;
    init.pull = GPIO_NOPULL;
    init.output_type = GPIO_OUTPUT_PUSHPULL;
    std_gpio_init(DPS_CS1237_SCLK_PORT, &init);

    /* DOUT：输入，开内部上拉保证芯片上电前为高（非就绪） */
    std_gpio_struct_init(&init);
    init.pin = DPS_CS1237_DOUT_PIN;
    init.mode = GPIO_MODE_INPUT;
    init.pull = GPIO_PULLUP;
    std_gpio_init(DPS_CS1237_DOUT_PORT, &init);

#if CS1237_USING_DOUT_EXTI
    /* 信号量必须先于 EXTI/NVIC 初始化，避免 ISR 访问未初始化对象 */
    (void)rt_sem_init(&s_ready_sem, "cs1237", 0, RT_IPC_FLAG_FIFO);

    std_exti_struct_init(&exti);
    exti.line_id = DPS_CS1237_DOUT_EXTI_LINE;
    exti.mode    = EXTI_MODE_INTERRUPT;
    exti.trigger = EXTI_TRIGGER_FALLING;
    exti.gpio_id = DPS_CS1237_DOUT_EXTI_PORT;

    /* 先清掉初始化前的残留边沿，再配置下降沿触发 */
    std_exti_clear_pending(exti.line_id);
    std_exti_init(&exti);

    /* 有意在此处配置 NVIC：cs1237_init() 由 main() -> sensor_init() 调用，
     * 早于测量线程启动；放在这里可让 sensor 抽象层继续隐藏 CS1237 细节。 */
    NVIC_SetPriority(DPS_CS1237_DOUT_EXTI_IRQn, NVIC_PRIO_3);
    NVIC_EnableIRQ(DPS_CS1237_DOUT_EXTI_IRQn);
#endif
}

#if CS1237_USING_DOUT_EXTI
/**
* @brief  DOUT 下降沿中断处理（由 EXTI0_1_IRQHandler 调用）
* @retval 无
* @note   ISR 里只清挂起位并释放“转换完成”令牌，不读数据、不延时。
*         读取期间下降沿触发已被 cs1237_read_raw() 关闭，不会收到数据位翻转。
*/
void cs1237_dout_falling_isr(void)
{
    std_exti_clear_pending(DPS_CS1237_DOUT_EXTI_LINE);
    (void)rt_sem_release(&s_ready_sem);
}
#endif

/**
* @brief  读取一次原始转换值
* @param  raw        输出：24 位补码符号扩展后的原始值
* @param  timeout_ms 等待就绪的超时时间（ms），0 = 不等待（非阻塞查询）
* @retval CS1237_OK 成功；CS1237_ERR_PARAM 参数错误；CS1237_ERR_TIMEOUT 未就绪
*/
int32_t cs1237_read_raw(int32_t *raw, uint32_t timeout_ms)
{
    uint32_t value = 0U;
    uint8_t i;

    if (raw == RT_NULL)
    {
        return CS1237_ERR_PARAM;
    }

    if (!cs1237_wait_ready(timeout_ms))
    {
        return CS1237_ERR_TIMEOUT;
    }

#if CS1237_USING_DOUT_EXTI
    /* 读取期间 DOUT 变成数据线，1→0 会产生下降沿；先关触发，避免假令牌 */
    std_exti_falling_trigger_disable(DPS_CS1237_DOUT_EXTI_LINE);
#endif

    /* 24 位数据，MSB 在前 */
    for (i = 0U; i < 24U; i++)
    {
        value = (value << 1) | cs1237_clock_pulse(true);
    }

    /* 第 25/26 个脉冲输出寄存器写状态，第 27 个脉冲把 DOUT 拉高并结束本周期 */
    for (i = 0U; i < 3U; i++)
    {
        (void)cs1237_clock_pulse(false);
    }

#if CS1237_USING_DOUT_EXTI
    /* 清掉读取期间可能残留的挂起位，再恢复下降沿触发 */
    std_exti_clear_pending(DPS_CS1237_DOUT_EXTI_LINE);
    std_exti_falling_trigger_enable(DPS_CS1237_DOUT_EXTI_LINE);
#endif

    /* 24 位补码符号扩展到 32 位 */
    if ((value & 0x00800000UL) != 0U)
    {
        value |= 0xFF000000UL;
    }

    *raw = (int32_t)value;

    return CS1237_OK;
}

#endif /* DPS_SENSOR_CS1237 */
