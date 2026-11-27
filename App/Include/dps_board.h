/************************************************************************************************/
/**
* @file               dps_board.h
* @author             2088 Project
* @brief              板级引脚定义（唯一来源）：与原理图网络名一一对应。
*                     原硬件连接说明未随新工程保留；新板接线以本文件为准并需按原理图核对。
*                     修改硬件时先改本文件，驱动层只引用这里的宏。
*
**************************************************************************************************
* @attention
* 有效电平约定（由原理图拓扑推导）：
*   - 继电器 JQ1：高电平吸合（PA2 -> Q1 -> K1）
*   - 光耦输入 IO_INPUT1/2：光耦导通时 MCU 引脚为低（外接 1k 上拉到 3.3V）
*   - 按键 KEY2~KEY4：按下为低（外接 10k 上拉）
*   - 指示灯 LED2~LED4：低电平点亮（3.3V -> LED -> 5.1k -> MCU）
*
* 未在本文件定义的引脚：
*   PA13/PA14 保留 SWD；PF4/BOOT0 保留启动下拉；NRST/PF3 为复位输入。
*
* 图纸核查项（原硬件连接说明第 9 节，该文档未随新工程保留）：
*   1. CS1237 的数字接口电压必须与 MCU 一致（3.3V）：DOUT/SCLK 及上拉不得接 5V，
*      否则 PF1/PF2 超出手册输入上限（VDD+0.3V）。新板需实测确认。
*   2. U6 丝印型号（CIU32F032K8Tx vs CIU32F646K8T7）待核实。
*
* 已移除：四位数码管 LED1（SMA410564）的段线/位选定义随显示驱动一并删除，
*   PA9~PA12、PA15、PB1、PB3~PB8 当前未占用，可供新外设使用。
*   按键从 4 个减为 3 个：KEY1（PA3）不再使用，PA3 改作 PT100 温度采集（ADC_IN3）。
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
/*                                      三个按键 SW2~SW4                                        */
/************************************************************************************************/
/* 新硬件保留原 KEY2~KEY4，KEY1（PA3）已取消；编号沿用原理图网络名。 */
#define DPS_KEY2_PORT                   GPIOA
#define DPS_KEY2_PIN                    GPIO_PIN_4          /* PA4 / KEY2，按下为低 */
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
/*                第一版显示：LCM59020 + HT1620（HT1620 三线串行）                              */
/************************************************************************************************/
/* 工程假设：新板原理图未随工程保留，暂时沿用原四位数码管释放出来的 PB3~PB5。
 * 已避开 PA9~PA12（LPUART1/UART1/I2C1 复用）和 PA13/PA14（SWD）。
 * 原理图确认后只改本节的 PORT/PIN/CLK 三组宏。
 *
 * 资料冲突：LCM59020 模组说明写 CS 高有效、RC 256K 时钟；HT1620 手册为 CS 低有效、
 * 32.768kHz 晶振。驱动按 HT1620 手册实现（CS 低有效、不发送时钟源命令）。
 * 若实物 CS 经反相器，把 ht1620.c 的 HT1620_CS_ACTIVE_HIGH 改为 1。 */
#define DPS_HT1620_GPIO_CLK             RCC_PERIPH_CLK_GPIOB
#define DPS_HT1620_CS_PORT              GPIOB
#define DPS_HT1620_CS_PIN               GPIO_PIN_3          /* PB3 / 原 SEG_C */
#define DPS_HT1620_WR_PORT              GPIOB
#define DPS_HT1620_WR_PIN               GPIO_PIN_4          /* PB4 / 原 SEG_D */
#define DPS_HT1620_DATA_PORT            GPIOB
#define DPS_HT1620_DATA_PIN             GPIO_PIN_5          /* PB5 / 原 SEG_E */

/* 第二版显示：ZKYD-COG12864B-035 / ST7567 128×64，4-SPI + 硬件 SPI2。
 *
 * 引脚仍是占位（第二版原理图未随工程保留），先按 LQFP32 空闲脚和 3-2 复用表选择：
 *   PB8 = SPI2_SCK  (AF0)
 *   PB7 = SPI2_MOSI (AF0)
 *   PB6 = CSB       (普通 GPIO，低有效)
 *   PA15= A0        (普通 GPIO，0=命令/1=数据)
 *   PB1 = RST       (普通 GPIO，低有效)
 * 原理图确认后只改本节 PORT/PIN/AF 宏。
 *
 * 资料冲突：模组说明把 CSB 写成高有效、VDD 写成 +5.0V；ST7567 手册为 CSB 低有效，
 * 且 VDD 绝对最大 4.0V。驱动按 ST7567 手册/u8g2 实现，模块按 3.3V 供电。
 * 若实物 CSB 经反相器，把 display_st7567.c 的 DPS_ST7567_CS_ACTIVE_HIGH 改为 1。 */
#define DPS_ST7567_SPI                  SPI2
#define DPS_ST7567_SPI_CLK              RCC_PERIPH_CLK_SPI2
#define DPS_ST7567_SPI_AF               GPIO_AF0_SPI2
#define DPS_ST7567_SCK_PORT             GPIOB
#define DPS_ST7567_SCK_PIN              GPIO_PIN_8          /* PB8 / SPI2_SCK */
#define DPS_ST7567_MOSI_PORT            GPIOB
#define DPS_ST7567_MOSI_PIN             GPIO_PIN_7          /* PB7 / SPI2_MOSI */
#define DPS_ST7567_CSB_PORT             GPIOB
#define DPS_ST7567_CSB_PIN              GPIO_PIN_6          /* PB6 / 软件片选 */
#define DPS_ST7567_A0_PORT              GPIOA
#define DPS_ST7567_A0_PIN               GPIO_PIN_15         /* PA15 / 命令数据选择 */
#define DPS_ST7567_RST_PORT             GPIOB
#define DPS_ST7567_RST_PIN              GPIO_PIN_1          /* PB1 / 复位 */

/************************************************************************************************/
/*                              温度采集 PT100（ADC_IN3 / PA3）                                  */
/************************************************************************************************/
/* 硬件假设（第二版原理图未随工程保留，确认后只改本节）：
 *   1. PT100 一端接 GND，另一端接 PA3；上偏置电阻 R_ref 从 VREF(VDDA) 接到 PA3：
 *        V(PA3) = VREF × R_pt / (R_ref + R_pt)
 *      这是 DPS_TEMP_PT100_TO_GND=1 的接法（默认）。
 *      若实物是 PT100 接 VREF、R_ref 接 GND（电压随温度下降），把该宏改为 0。
 *   2. 默认 R_ref = 1 kΩ，与 PT100 串联后的电流约 3 mA：
 *        0 °C   → V≈0.300 V，ADC 码≈372
 *        200 °C → V≈0.492 V，ADC 码≈612
 *      12 位 ADC 下约 0.8 °C/LSB；PT100 自热约 0.9 mW（0 °C），
 *      对静止空气中的薄膜 PT100 已接近 1 mW 上限。若探头偏小或散热差，
 *      可把 R_ref 改为 1.5 kΩ~2.2 kΩ（自热下降、分辨率劣化到 1.2~2 °C/LSB）。
 *      分压上端必须与 ADC 参考电压同源（VDDA），否则比值法换算不成立。
 *      绝对精度还受 12 位 ADC 的偏移/增益误差限制（手册偏移最大 4 LSB），
 *      简单分压方案通常只能做到 ±2~3 °C；用于压力温度补偿足够，高精度测温需外部运放/ADC。
 *   3. PA3 在 LQFP32 上是 ADC_IN3（数据手册表 3-1），原 KEY1 已取消，现用于 PT100 输入。
 *      ADC 通道 0/1/2 已被光耦输入 PA0/PA1/PA2 占用，通道 6 被 CS1237 的 PF2 占用，
 *      不要把这些引脚改到本驱动上。
 *   4. ADC 采用轮询，不配中断；由测量线程每秒调用一次 sensor_temp_update()。 */
#define DPS_TEMP_ADC_GPIO_CLK           RCC_PERIPH_CLK_GPIOA
#define DPS_TEMP_ADC_PORT               GPIOA
#define DPS_TEMP_ADC_PIN                GPIO_PIN_3          /* PA3 / ADC_IN3 */
#define DPS_TEMP_ADC_CHANNEL            ADC_CHANNEL_3
#define DPS_TEMP_RREF_OHM               (1000U)             /* 上偏置电阻，Ω */
#define DPS_TEMP_PT100_TO_GND           (1)                 /* 1=PT100 接 GND；0=PT100 接 VREF */

/************************************************************************************************/
/*                                  压力采集 CS1237（U2）                                       */
/************************************************************************************************/
/* 引脚沿用原压力 ADC 位置（PF1/PF2）；新板若改线，只需改这里与下面的 EXTI 线号。 */
#define DPS_CS1237_DOUT_PORT            GPIOF
#define DPS_CS1237_DOUT_PIN             GPIO_PIN_1          /* PF1，DRDY/DOUT（低=转换完成） */
#define DPS_CS1237_SCLK_PORT            GPIOF
#define DPS_CS1237_SCLK_PIN             GPIO_PIN_2          /* PF2，SCLK 输出 */

/* PF1 对应 EXTI 线 1，端口选择 GPIOF（见 std_exti.h 的 std_exti_set_gpio）。
 * 该线用于“转换完成”（DOUT 下降沿）中断，读取数据期间必须关闭下降沿触发。 */
#define DPS_CS1237_DOUT_EXTI_LINE       EXTI_LINE_GPIO_PIN1
#define DPS_CS1237_DOUT_EXTI_PORT       EXTI_GPIOF
#define DPS_CS1237_DOUT_EXTI_IRQn       EXTI0_1_IRQn

/************************************************************************************************/
/*                                     CS1237 时序参数                                          */
/************************************************************************************************/
/* SCLK 高/低电平脉宽典型 455ns，取 1us；连续高 >100us 才进入 PowerDown，读写脉冲远低于该门限 */
#define CS1237_SCLK_HALF_US             (1U)
/* 10Hz 首帧建立约 t1 2ms + t2 300ms；500ms 覆盖上电/唤醒后的首帧，留足余量 */
#define CS1237_READY_TIMEOUT_MS         (500U)

#ifdef __cplusplus
}
#endif

#endif /* DPS_BOARD_H */
