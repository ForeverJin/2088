/************************************************************************************************/
/**
* @file               bsp_gpio.c
* @author             Digital Pressure Switch Project
* @brief              离散 I/O 实现：继电器、光耦输入、指示灯。
*                     引脚与有效电平见 dps_board.h / 硬件连接说明第 5~7 节。
*
**************************************************************************************************
* @attention
* 初始化顺序很重要：先把输出寄存器写成安全电平（继电器释放、指示灯灭），
* 再把引脚切换成输出模式，避免上电瞬间继电器误吸合或指示灯闪一下。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include "bsp_gpio.h"

/*-------------------------------------------variables------------------------------------------*/
/* 独立指示灯引脚表，索引与 bsp_led_t 一致 */
static const struct
{
    GPIO_t  *port;
    uint32_t pin;
} led_pins[BSP_LED_NUM] =
{
    { DPS_LED2_PORT, DPS_LED2_PIN },
    { DPS_LED3_PORT, DPS_LED3_PIN },
    { DPS_LED4_PORT, DPS_LED4_PIN },
};

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  把一个引脚配置成推挽输出，并预先写入指定电平
* @param  port  GPIO 端口
* @param  pin   引脚掩码
* @param  level true=高电平，false=低电平（在切换为输出前写入 ODR）
* @retval 无
* @note   输出级为推挽、无内部上下拉；外部电路已提供确定电平。
*/
static void bsp_gpio_config_output(GPIO_t *port, uint32_t pin, bool level)
{
    std_gpio_init_t init;

    /* 先写 ODR：此时引脚还是输入/模拟，写入不会驱动外部电路 */
    if (level)
    {
        std_gpio_set_pin(port, pin);
    }
    else
    {
        std_gpio_reset_pin(port, pin);
    }

    std_gpio_struct_init(&init);
    init.pin = pin;
    init.mode = GPIO_MODE_OUTPUT;
    init.pull = GPIO_NOPULL;
    init.output_type = GPIO_OUTPUT_PUSHPULL;
    std_gpio_init(port, &init);
}

/**
* @brief  把一个引脚配置成输入
* @param  port  GPIO 端口
* @param  pin   引脚掩码
* @retval 无
* @note   光耦输入与按键均有外部上拉，内部不再开上下拉，避免并联改变阈值。
*/
static void bsp_gpio_config_input(GPIO_t *port, uint32_t pin)
{
    std_gpio_init_t init;

    std_gpio_struct_init(&init);
    init.pin = pin;
    init.mode = GPIO_MODE_INPUT;
    init.pull = GPIO_NOPULL;
    std_gpio_init(port, &init);
}

/**
* @brief  板级离散 I/O 初始化
* @retval 无
* @note   上电默认状态：继电器释放（PA2 低）、三个指示灯全灭（高电平）、
*         两路光耦输入与四个按键为输入。按键与数码管分别由 bsp_key / bsp_seg 初始化。
*/
void bsp_gpio_init(void)
{
    uint8_t i;

    /* 使能所用端口时钟 */
    std_rcc_gpio_clk_enable(DPS_GPIOA_CLK);
    std_rcc_gpio_clk_enable(DPS_GPIOB_CLK);

    /* 继电器：先输出低电平（Q1 截止、K1 释放），再切输出模式 */
    bsp_gpio_config_output(DPS_RELAY_PORT, DPS_RELAY_PIN, false);

    /* 指示灯：低电平点亮，先写高电平（灭）再切输出 */
    for (i = 0U; i < (uint8_t)BSP_LED_NUM; i++)
    {
        bsp_gpio_config_output(led_pins[i].port, led_pins[i].pin, true);
    }

    /* 两路光耦输入：外部 1k 上拉到 3.3V，光耦导通时被拉低 */
    bsp_gpio_config_input(DPS_IN1_PORT, DPS_IN1_PIN);
    bsp_gpio_config_input(DPS_IN2_PORT, DPS_IN2_PIN);
}

/**
* @brief  设置继电器状态
* @param  on true=吸合（PA2 高，COMM-NO 导通），false=释放（COMM-NC 导通）
* @retval 无
*/
void bsp_relay_set(bool on)
{
    if (on)
    {
        std_gpio_set_pin(DPS_RELAY_PORT, DPS_RELAY_PIN);
    }
    else
    {
        std_gpio_reset_pin(DPS_RELAY_PORT, DPS_RELAY_PIN);
    }
}

/**
* @brief  读取继电器当前输出状态
* @retval true=吸合，false=释放
*/
bool bsp_relay_get(void)
{
    return std_gpio_get_output_pin(DPS_RELAY_PORT, DPS_RELAY_PIN);
}

/**
* @brief  读取外部输入 1 的有效状态
* @retval true=光耦导通（输入有效），false=未导通
*/
bool bsp_input1_active(void)
{
    return !std_gpio_get_input_pin(DPS_IN1_PORT, DPS_IN1_PIN);
}

/**
* @brief  读取外部输入 2 的有效状态
* @retval true=光耦导通（输入有效），false=未导通
*/
bool bsp_input2_active(void)
{
    return !std_gpio_get_input_pin(DPS_IN2_PORT, DPS_IN2_PIN);
}

/**
* @brief  设置指示灯
* @param  led 指示灯编号（BSP_LED2/3/4）
* @param  on  true=点亮（输出低），false=熄灭（输出高）
* @retval 无
*/
void bsp_led_set(bsp_led_t led, bool on)
{
    if ((uint32_t)led >= (uint32_t)BSP_LED_NUM)
    {
        return;
    }

    if (on)
    {
        std_gpio_reset_pin(led_pins[led].port, led_pins[led].pin);
    }
    else
    {
        std_gpio_set_pin(led_pins[led].port, led_pins[led].pin);
    }
}

/**
* @brief  翻转指示灯
* @param  led 指示灯编号（BSP_LED2/3/4）
* @retval 无
*/
void bsp_led_toggle(bsp_led_t led)
{
    if ((uint32_t)led >= (uint32_t)BSP_LED_NUM)
    {
        return;
    }

    std_gpio_toggle_pin(led_pins[led].port, led_pins[led].pin);
}
