/************************************************************************************************/
/**
* @file               dps_board.h
* @author             Digital Pressure Switch Project
* @brief              板级引脚定义（唯一来源）：与原理图网络名一一对应。
*                     依据 ../DOC/硬件连接说明.md（BDZKYLKG_V3.0.SchDoc，SHA256 0B99AC83...）。
*                     修改硬件时先改本文件，驱动层只引用这里的宏。
*
**************************************************************************************************
* @attention
* 有效电平约定（由原理图拓扑推导）：
*   - 继电器 JQ1：高电平吸合（PA2 -> Q1 -> K1）
*   - 光耦输入 IO_INPUT1/2：光耦导通时 MCU 引脚为低（外接 1k 上拉到 3.3V）
*   - 按键 KEY1~KEY4：按下为低（外接 10k 上拉）
*   - 指示灯 LED2~LED4：低电平点亮（3.3V -> LED -> 5.1k -> MCU）
*   - 数码管：共阳位驱动（PNP），位选与段线均低有效
*
* 未在本文件定义的引脚：
*   PA13/PA14 保留 SWD；PF4/BOOT0 保留启动下拉；NRST/PF3 为复位输入。
*
* 图纸核查项（详见硬件连接说明第 9 节）：
*   1. PB1 为低驱 I/O，灌/拉电流上限 0.5mA，却经 1k 基极电阻驱动 Q4，
*      机械上超出该引脚的驱动能力；数码管 M4 位可能偏暗，持续点亮前需实测。
*   2. 段线 A~H 无串联限流电阻，亮度/电流需实测确认。
*   3. HX710B 的 DOUT/SCK 经 5.1k 上拉到 +5V，而 MCU 为 3.3V 供电。
*      数据手册表 4-1 规定引脚输入上限 VDD+0.3V，直接连接超出该限制，
*      PF1 的 5V 输入需硬件确认（电平转换/改供电）后再长期使用。
*   4. U6 丝印型号（CIU32F032K8Tx vs CIU32F646K8T7）待核实。
*
* @note 引脚号均为 LQFP32 封装：PA0=5 PA1=6 PA2=7 PA3=8 PA4=9 PA5=10 PA6=11
*       PA7=12 PA8=16 PB0=17 PB1=18 PA9=19 PA10=20 PA11=21 PA12=22
*       PA15=25 PB3=26 PB4=27 PB5=28 PB6=29 PB7=30 PB8=32 PF1=2 PF2=3
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef DPS_BOARD_H
#define DPS_BOARD_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "std.h"

/*-------------------------------------------defines--------------------------------------------*/

/************************************************************************************************/
/*                                       GPIO 端口时钟                                          */
/************************************************************************************************/
#define DPS_GPIOA_CLK                   RCC_PERIPH_CLK_GPIOA
#define DPS_GPIOB_CLK                   RCC_PERIPH_CLK_GPIOB
#define DPS_GPIOF_CLK                   RCC_PERIPH_CLK_GPIOF

/************************************************************************************************/
/*                                  继电器输出（P4：NC/COMM/NO）                                */
/************************************************************************************************/
#define DPS_RELAY_PORT                  GPIOA
#define DPS_RELAY_PIN                   GPIO_PIN_2          /* PA2 / JQ1，高电平吸合 */

/************************************************************************************************/
/*                                  两路光耦输入（P3.2 / P3.3）                                 */
/************************************************************************************************/
#define DPS_IN1_PORT                    GPIOA
#define DPS_IN1_PIN                     GPIO_PIN_0          /* PA0 / IO_INPUT1，导通为低 */
#define DPS_IN2_PORT                    GPIOA
#define DPS_IN2_PIN                     GPIO_PIN_1          /* PA1 / IO_INPUT2，导通为低 */

/************************************************************************************************/
/*                                      四个按键 SW1~SW4                                        */
/************************************************************************************************/
#define DPS_KEY1_PORT                   GPIOA
#define DPS_KEY1_PIN                    GPIO_PIN_3          /* PA3 / KEY1，按下为低 */
#define DPS_KEY2_PORT                   GPIOA
#define DPS_KEY2_PIN                    GPIO_PIN_4          /* PA4 / KEY2 */
#define DPS_KEY3_PORT                   GPIOA
#define DPS_KEY3_PIN                    GPIO_PIN_5          /* PA5 / KEY3 */
#define DPS_KEY4_PORT                   GPIOA
#define DPS_KEY4_PIN                    GPIO_PIN_6          /* PA6 / KEY4 */

/************************************************************************************************/
/*                                  三个独立指示灯 LED2~LED4                                    */
/************************************************************************************************/
#define DPS_LED2_PORT                   GPIOA
#define DPS_LED2_PIN                    GPIO_PIN_7          /* PA7 / LEDE，低电平点亮 */
#define DPS_LED3_PORT                   GPIOA
#define DPS_LED3_PIN                    GPIO_PIN_8          /* PA8 / LEDF，低电平点亮 */
#define DPS_LED4_PORT                   GPIOB
#define DPS_LED4_PIN                    GPIO_PIN_0          /* PB0 / LEDG，低电平点亮 */

/************************************************************************************************/
/*                            四位数码管 LED1（SMA410564）段线 A~H                              */
/************************************************************************************************/
#define DPS_SEG_A_PORT                  GPIOA
#define DPS_SEG_A_PIN                   GPIO_PIN_12         /* PA12 */
#define DPS_SEG_B_PORT                  GPIOA
#define DPS_SEG_B_PIN                   GPIO_PIN_15         /* PA15 */
#define DPS_SEG_C_PORT                  GPIOB
#define DPS_SEG_C_PIN                   GPIO_PIN_3          /* PB3  */
#define DPS_SEG_D_PORT                  GPIOB
#define DPS_SEG_D_PIN                   GPIO_PIN_4          /* PB4  */
#define DPS_SEG_E_PORT                  GPIOB
#define DPS_SEG_E_PIN                   GPIO_PIN_5          /* PB5  */
#define DPS_SEG_F_PORT                  GPIOB
#define DPS_SEG_F_PIN                   GPIO_PIN_6          /* PB6  */
#define DPS_SEG_G_PORT                  GPIOB
#define DPS_SEG_G_PIN                   GPIO_PIN_7          /* PB7  */
#define DPS_SEG_H_PORT                  GPIOB
#define DPS_SEG_H_PIN                   GPIO_PIN_8          /* PB8，推测为小数点，需实测 */

/************************************************************************************************/
/*                          四位数码管位选 M1~M4（PNP 高侧，低有效）                             */
/************************************************************************************************/
#define DPS_DIG_M1_PORT                 GPIOA
#define DPS_DIG_M1_PIN                  GPIO_PIN_11         /* PA11 / LEDD / Q7 */
#define DPS_DIG_M2_PORT                 GPIOA
#define DPS_DIG_M2_PIN                  GPIO_PIN_10         /* PA10 / LEDC / Q6 */
#define DPS_DIG_M3_PORT                 GPIOA
#define DPS_DIG_M3_PIN                  GPIO_PIN_9          /* PA9  / LEDB / Q5 */
#define DPS_DIG_M4_PORT                 GPIOB
#define DPS_DIG_M4_PIN                  GPIO_PIN_1          /* PB1  / LEDA / Q4（低驱） */

/************************************************************************************************/
/*                                  压力采集 HX710B（U2）                                       */
/************************************************************************************************/
#define DPS_HX710B_DOUT_PORT            GPIOF
#define DPS_HX710B_DOUT_PIN             GPIO_PIN_1          /* PF1，数据输入（外部 5.1k 上拉到 5V） */
#define DPS_HX710B_SCK_PORT             GPIOF
#define DPS_HX710B_SCK_PIN              GPIO_PIN_2          /* PF2，时钟输出（外部 5.1k 上拉到 5V） */

/* PF1 对应 EXTI 线 1，端口选择 GPIOF（见 std_exti.h 的 std_exti_set_gpio）。
 * 该线用于“转换完成”（DOUT 下降沿）中断，读取数据期间必须关闭下降沿触发。 */
#define DPS_HX710B_DOUT_EXTI_LINE       EXTI_LINE_GPIO_PIN1
#define DPS_HX710B_DOUT_EXTI_PORT       EXTI_GPIOF
#define DPS_HX710B_DOUT_EXTI_IRQn       EXTI0_1_IRQn

/************************************************************************************************/
/*                                     HX710B 时序参数                                          */
/************************************************************************************************/
/* HX710 系列时序：PD_SCK 高/低电平各 ≥0.2us，连续高电平 >60us 进入掉电。
*  取约 1~2us 的脉冲宽度，既满足最小值又远小于掉电门限。 */
#define HX710B_SCK_HALF_US              (1U)
/* 上电/复位后首次数转换时间与输出速率有关（10Hz 型号约 100ms），留足余量 */
#define HX710B_READY_TIMEOUT_MS         (400U)

#ifdef __cplusplus
}
#endif

#endif /* DPS_BOARD_H */
