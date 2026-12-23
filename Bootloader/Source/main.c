/************************************************************************************************/
/**
* @file               main.c
* @author             2088 Project
* @brief              Bootloader 入口：上电判定 → 跳转应用 或 进入 RS485 有线升级模式。
*
*                     启动条件（按顺序）：
*                       1. 上电同时按住 KEY2 + KEY3：留在升级模式（手动强制）；
*                       2. RAM 握手字 + 软件复位标志（应用经 485 指令请求）：留在升级模式；
*                       3. 否则 bl_boot_check()：启动记录有效、向量表合理且应用区 CRC32 相符
*                          → 跳转到 APP_BASE；
*                       4. 否则（无记录 / 记录无效 / CRC 不符）→ 留在升级模式。
*                     升级模式运行 bl_proto_run()（帧格式与命令见 bl_proto.h），
*                     END 提交成功或 REBOOT 后由协议层复位；复位后正常启动应用。
*
*                     跳转前把 WRP bit0 置 0，保护 0x08000000 起 8 KB（本镜像 + 启动记录），
*                     应用运行期间这两个区域不可擦写。
*                     看门狗最先启动（约 4.1 s）；升级模式主循环每轮喂狗，初始化或协议处理
*                     卡死会复位回 Bootloader。仅经 485 指令进入时，若 60 s 无非 PING 的有效升级帧
*                     （上位机 PING 保活不计）且镜像仍有效，自动复位回应用（防止误触发后设备停在这里）。
*                     升级时段码屏不驱动（无显示），只应答 RS485。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <stddef.h>
#include "bl_layout.h"
#include "bl_sys.h"
#include "bl_uart.h"
#include "bl_flash.h"
#include "bl_proto.h"
#include "common.h"
#include "dps_board.h"
#include "std.h"

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  读取按键是否按下（外部 10k 上拉 + 100nF，按下为低）
* @param  port 端口
* @param  pin  引脚
* @retval true=按下
*/
static bool bl_key_is_down(GPIO_t *port, uint32_t pin)
{
    return !std_gpio_get_input_pin(port, pin);
}

/**
* @brief  按键入口：上电时 KEY2 + KEY3 同时按住则留在升级模式
* @retval true=请求进入升级模式
* @note   配置与 bsp_key.c 一致：输入、不开内部上下拉（板上已有 10k + 100nF）。
*/
static bool bl_entry_hold_requested(void)
{
    std_gpio_init_t gpio;

    std_rcc_gpio_clk_enable(DPS_GPIOF_CLK);

    std_gpio_struct_init(&gpio);
    gpio.mode = GPIO_MODE_INPUT;
    gpio.pull = GPIO_NOPULL;
    gpio.pin = DPS_KEY2_PIN;
    std_gpio_init(DPS_KEY2_PORT, &gpio);
    gpio.pin = DPS_KEY3_PIN;
    std_gpio_init(DPS_KEY3_PORT, &gpio);

    bl_delay_ms(20U);                                           /* 等上电电平稳定 */
    if (!(bl_key_is_down(DPS_KEY2_PORT, DPS_KEY2_PIN) &&
          bl_key_is_down(DPS_KEY3_PORT, DPS_KEY3_PIN)))
    {
        return false;
    }
    bl_delay_ms(10U);                                           /* 二次确认 */
    return bl_key_is_down(DPS_KEY2_PORT, DPS_KEY2_PIN) &&
           bl_key_is_down(DPS_KEY3_PORT, DPS_KEY3_PIN);
}

/**
* @brief  应用请求入口：RAM 握手字 + 软件复位标志
* @retval true=请求进入升级模式
* @note   只在复位原因为软件复位时认（冷上电 SRAM 内容随机，不会误触发）；
*         读取后总是清零这两个字，避免残留魔数让之后的无关软件复位再进升级模式。
*/
static bool bl_handshake_requested(void)
{
    volatile uint32_t *hs = (volatile uint32_t *)BL_HANDSHAKE_ADDR;
    uint32_t w0 = hs[0];
    uint32_t w1 = hs[1];

    hs[0] = 0U;
    hs[1] = 0U;

    return std_rcc_get_reset_flag(RCC_RESET_FLAG_SW) &&
           (w0 == BL_HANDSHAKE_MAGIC) &&
           (w1 == (uint32_t)(~BL_HANDSHAKE_MAGIC));
}

/**
* @brief  跳转前最后一步（嵌入式汇编）：换栈 → 写 VTOR → 开中断 → 跳转
* @param  sp        应用初始 MSP（APP_BASE 处第一个字）
* @param  reset_vec 应用复位向量（APP_BASE + 4，Thumb 地址）
* @param  app_base  应用基址（写入 SCB->VTOR）
* @param  vtor_addr SCB->VTOR 地址（由调用方传入，避免汇编里的字面量池）
* @retval 无（不返回）
* @note   从换栈那一条起不再访问本镜像的栈和数据；开中断在换栈与 VTOR 之后。
*/
__asm void bl_jump_asm(uint32_t sp, uint32_t reset_vec, uint32_t app_base, uint32_t vtor_addr)
{
    MSR      MSP, r0
    STR      r2, [r3]
    DSB
    ISB
    CPSIE    i
    BX       r1
}

/**
* @brief  跳转到应用
* @retval 无（不返回）
* @note   先置 WRP 保护 Bootloader 区；停 SysTick、清 NVIC 使能/挂起，避免残留中断。
*/
static void bl_jump_to_app(void)
{
    uint32_t sp = *(volatile const uint32_t *)APP_BASE;
    uint32_t rv = *(volatile const uint32_t *)(APP_BASE + 4U);

    bl_flash_protect_bootloader();

    __disable_irq();
    SysTick->CTRL = 0U;
    SysTick->LOAD = 0U;
    SysTick->VAL = 0U;
    NVIC->ICER[0] = 0xFFFFFFFFUL;
    NVIC->ICPR[0] = 0xFFFFFFFFUL;
    __DSB();
    __ISB();

    bl_jump_asm(sp, rv, APP_BASE, (uint32_t)&SCB->VTOR);
}

/**
* @brief  Bootloader 入口
* @retval 不会返回
*/
int main(void)
{
    bl_record_t rec;
    bool hold;
    bool handshake;

    iwdg_init();                                                /* 看门狗最先启动（后续卡死能复位重来） */
    system_clock_config();
    bl_sys_tick_init();

    hold = bl_entry_hold_requested();
    handshake = bl_handshake_requested();                       /* 总是调用：顺带清掉残留魔数 */

    if (!hold && !handshake)
    {
        if (bl_boot_check(&rec) == BL_APPLICATION_READY)
        {
            bl_jump_to_app();
        }
    }

    /* 留在升级模式：RS485 收命令，直到 END 提交成功或 REBOOT 后复位；
     * 经 485 指令进入（且没按按键）时允许空闲超时自动回应用。 */
    bl_uart_init(BL_UART_BAUD);
    bl_uart_rx_flush();
    bl_proto_run(handshake && !hold);

    for (;;)
    {
        std_iwdg_refresh();
    }
}
