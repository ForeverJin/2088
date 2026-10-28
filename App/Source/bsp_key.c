/************************************************************************************************/
/**
* @file               bsp_key.c
* @author             Digital Pressure Switch Project
* @brief              四个按键的采样与消抖实现。
*
**************************************************************************************************
* @attention
* 按键为机械触点（TS665CJ），外部 10k 上拉 + 100nF 对地，按下为低。
* 外部 RC 名义时间常数约 1ms，软件仍按 BSP_KEY_DEBOUNCE_SCANS 次一致采样消抖。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include "bsp_key.h"

/*-------------------------------------------variables------------------------------------------*/
typedef struct
{
    GPIO_t  *port;
    uint32_t pin;
    uint8_t  down;              /* 消抖后的状态：1=按下 */
    uint8_t  count;             /* 与当前消抖状态相反的连续采样次数 */
    uint8_t  press_event;       /* 按下事件锁存，读后清除 */
} bsp_key_ctx_t;

static bsp_key_ctx_t key_ctx[BSP_KEY_NUM] =
{
    { DPS_KEY1_PORT, DPS_KEY1_PIN, 0U, 0U, 0U },
    { DPS_KEY2_PORT, DPS_KEY2_PIN, 0U, 0U, 0U },
    { DPS_KEY3_PORT, DPS_KEY3_PIN, 0U, 0U, 0U },
    { DPS_KEY4_PORT, DPS_KEY4_PIN, 0U, 0U, 0U },
};

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  按键初始化
* @retval 无
* @note   外部已有 10k 上拉，内部不再开上下拉；否则并联后改变释放时的电平上升时间。
*/
void bsp_key_init(void)
{
    std_gpio_init_t init;
    uint8_t i;

    std_rcc_gpio_clk_enable(DPS_GPIOA_CLK);

    std_gpio_struct_init(&init);
    init.mode = GPIO_MODE_INPUT;
    init.pull = GPIO_NOPULL;

    for (i = 0U; i < (uint8_t)BSP_KEY_NUM; i++)
    {
        init.pin = key_ctx[i].pin;
        std_gpio_init(key_ctx[i].port, &init);

        key_ctx[i].down = 0U;
        key_ctx[i].count = 0U;
        key_ctx[i].press_event = 0U;
    }
}

/**
* @brief  按键扫描：周期调用（建议 5~10ms）
* @retval 无
* @note   只做状态机，不阻塞、不打印，可在任意线程周期任务中调用。
*/
void bsp_key_scan(void)
{
    uint8_t i;
    uint8_t sample;

    for (i = 0U; i < (uint8_t)BSP_KEY_NUM; i++)
    {
        /* 按下为低电平 */
        sample = std_gpio_get_input_pin(key_ctx[i].port, key_ctx[i].pin) ? 0U : 1U;

        if (sample == key_ctx[i].down)
        {
            key_ctx[i].count = 0U;
        }
        else if (++key_ctx[i].count >= BSP_KEY_DEBOUNCE_SCANS)
        {
            key_ctx[i].down = sample;
            key_ctx[i].count = 0U;

            if (sample != 0U)
            {
                key_ctx[i].press_event = 1U;
            }
        }
        else
        {
            /* 采样与当前状态不同但尚未达到消抖次数，保持原状态 */
        }
    }
}

/**
* @brief  读取按键消抖后的状态
* @param  key 按键编号
* @retval true=按下，false=释放（编号越界时返回 false）
*/
bool bsp_key_is_down(bsp_key_t key)
{
    if ((uint32_t)key >= (uint32_t)BSP_KEY_NUM)
    {
        return false;
    }

    return (key_ctx[key].down != 0U);
}

/**
* @brief  取一次按下事件（读后清除）
* @param  key 按键编号
* @retval true=自上次读取后发生过一次按下，false=无事件
* @note   事件在消抖确认后才置位，短按不会被漏掉；只保留"最近一次"事件。
*/
bool bsp_key_pressed_event(bsp_key_t key)
{
    bool event;

    if ((uint32_t)key >= (uint32_t)BSP_KEY_NUM)
    {
        return false;
    }

    event = (key_ctx[key].press_event != 0U);
    key_ctx[key].press_event = 0U;

    return event;
}
