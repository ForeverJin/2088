/************************************************************************************************/
/**
* @file               dps_board.h
* @author             2088 Project
* @brief              板级引脚定义（唯一来源）：与原理图网络名一一对应。
*                     原理图：2088GTTRS485.SchDoc（主控板）+ 2088GTTRS485-1.SchDoc（显示板），
*                     2026-12-07 修订版。
*                     修改硬件时先改本文件，驱动层只引用这里的宏。
*
**************************************************************************************************
* @attention
* 有效电平约定（由原理图拓扑推导）：
*   - 按键 KEY1~KEY3：按下为低（外接 10k 上拉 + 100nF 消抖）
*   - 段码屏 HT1620：CS# 低有效；WR# 写时钟；RD# 本设计不读显存，固定输出高
*   - 背光 BL：高电平点亮（PB7 -> Q1 2N7002 栅极）
*   - RS485 方向：PA8 同时接 DE 与 /RE，高电平=发送、低电平=接收
*
* 未在本文件定义的引脚：
*   PA0~PA2、PB0 新图空出；PA13/PA14 保留 SWD；
*   PF4/BOOT0 保留启动下拉；NRST/PF3 为复位输入。
*   （PA15、PB1 在下方“点阵屏”一节里登记为 ST7567 的占位引脚，段码屏硬件上仍是空闲脚。）
*
* 图纸核查项（显示板 2088GTTRS485-1，2026-12-07 修订）：
*   1. 【SEG 映射已修正】芯片 SEG0~SEG27 连续对应玻璃 SEG1~SEG28（U2 PIN5~PIN32），
*      芯片 SEG28~SEG31 空置；软件段表已按“玻璃 SEGn = 芯片 SEG(n-1)”重编。
*      显示板网络名已改为 TM1620_CS/WR/RD/DATA，主控板侧仍为 TM1622B_*（J1 逐脚对应）。
*   2. HT1620 固定 1/3 Bias + 4 COM（1/4 Duty），内部电荷泵 VEE=-VDD/2，
*      VLCD≈1.5×VDD≈4.95V，满足玻璃 1/4 Duty、1/3 Bias、VOP=5.0V 的要求；
*      旧 TM1622B 方案的 Duty/Bias 不匹配问题已随换型消除。
*   3. 单总线温度传感器 U6 的供电已按主控板 17:12 修订并入 VCC_3.3V（原 VCC_3V3 悬空问题关闭）。
*   4. U4 丝印型号（CIU32F032K8Tx vs CIU32F646K8T7）待核实。
*
* 已移除（本项目不使用）：
*   - 三个指示灯 LED2~LED4、继电器输出 JQ1、两路光耦输入的驱动已随旧业务删除；
*   - 四位数码管 LED1 的段线/位选定义随显示驱动删除；
*   - 压力 ADC 方案一 CS1237（PF1/PF2 已改作按键）；
*   - 第二版 ST7567 图形屏曾因“无此硬件”整节删除，现作为屏幕 B 的占位定义放回
*     （见下方“点阵屏”一节；PB6~PB8 在段码屏硬件上仍是 DATA/BL/KEY1）。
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
/*                                  三个按键 KEY1~KEY3                                         */
/************************************************************************************************/
/* 按下为低；外部 10k 上拉 + 100nF 对地，驱动不再开内部上下拉。 */
#define DPS_KEY1_PORT                   GPIOB
#define DPS_KEY1_PIN                    GPIO_PIN_8          /* PB8 / KEY1（J1.8，SW1） */
#define DPS_KEY2_PORT                   GPIOF
#define DPS_KEY2_PIN                    GPIO_PIN_1          /* PF1 / KEY2（J1.9，SW2） */
#define DPS_KEY3_PORT                   GPIOF
#define DPS_KEY3_PIN                    GPIO_PIN_2          /* PF2 / KEY3（J1.10，SW3） */

/************************************************************************************************/
/*                       段码屏：LCM59020 + HT1620（四线串行，含 RD）                          */
/************************************************************************************************/
/* 显示板 U4 = HT1620（64 LQFP），主控板经 J1 连接：
 *   PB3 = CS#    PB4 = WR#    PB5 = RD#（本设计只写不读，固定输出高）
 *   PB6 = DATA   PB7 = BL（背光使能，高电平点亮，经 Q1 2N7002）
 * 网络名：显示板为 TM1620_CS/WR/RD/DATA，主控板仍为 TM1622B_*（历史遗留，J1 逐脚对应）。
 *
 * SEG 接线（2026-12-07 修订，以原理图为准，display_lcm59020.c 的段表按此书写）：
 *   U4 SEG0~SEG27  -> U2 PIN5~PIN32（玻璃 SEG1~SEG28）
 *   U4 SEG28~SEG31 -> 悬空
 * 即：玻璃 SEGn 用芯片 SEG(n-1)，全段连续（上一版的 SEG9 断档已消除）。
 *
 * 玻璃 32 脚全部可用（D1~D8、S1~S34）；通用显示接口仍只用 D1~D5 五位。 */
#define DPS_HT1620_GPIO_CLK             RCC_PERIPH_CLK_GPIOB
#define DPS_HT1620_CS_PORT              GPIOB
#define DPS_HT1620_CS_PIN               GPIO_PIN_3          /* PB3 / 网络 TM1622B_CS -> CS# */
#define DPS_HT1620_WR_PORT              GPIOB
#define DPS_HT1620_WR_PIN               GPIO_PIN_4          /* PB4 / 网络 TM1622B_WR -> WR# */
#define DPS_HT1620_RD_PORT              GPIOB
#define DPS_HT1620_RD_PIN               GPIO_PIN_5          /* PB5 / 网络 TM1622B_RD -> RD#（固定输出高） */
#define DPS_HT1620_DATA_PORT            GPIOB
#define DPS_HT1620_DATA_PIN             GPIO_PIN_6          /* PB6 / 网络 TM1622B_DATA -> DATA */

#define DPS_LCD_BL_PORT                 GPIOB
#define DPS_LCD_BL_PIN                  GPIO_PIN_7          /* PB7 / BL(3.3V)，高电平点亮 */

/************************************************************************************************/
/*                点阵屏（屏幕 B）：ZKYD-COG12864B-035 / ST7567 128×64（硬件 SPI2，4 线）       */
/************************************************************************************************/
/* 只在 DPS_DISPLAY_PANEL=1（EIDE 的 2088_ST7567 Target）时被 display_st7567.c 使用；
 * 段码屏 Target 下这些宏没有任何引用。
 *
 * !! 引脚是占位值：仓库里没有点阵屏的原理图，上板前必须按实际接线核对 !!
 * 这里沿用旧版工程留下的占位分配，只保证符合数据手册表 3-2（端口复用功能映射）：
 *   PB8  = SPI2_SCK  (AF0)     PA15 = A0  (普通 GPIO，0=命令 / 1=数据)
 *   PB7  = SPI2_MOSI (AF0)     PB1  = RST (普通 GPIO，低有效)
 *   PB6  = CSB       (普通 GPIO，低有效；实物若经反相器，把 display_st7567.c 的
 *                     DPS_ST7567_CS_ACTIVE_HIGH 改为 1)
 *
 * 与当前主控板（2088GTTRS485，配段码屏）的冲突——按这组宏编出的固件不能烧到现有主控板上：
 *   PB8 现为 KEY1，PB7 现为段码屏背光 BL，PB6 现为 HT1620 DATA。
 * 现有主控板的空闲脚（PA0~PA2、PA15、PB0/PB1）凑不出一组完整的硬件 SPI2：按数据手册，
 * SPI2_MOSI 只在 PA10/PB7/PF2/PF3（AF0）与 PF1（AF2），SPI2_SCK 只在 PA0/PB0/PA11/PB8，
 * 所以点阵屏必须是另一版硬件。硬件确定后只改本节。
 * 资料冲突：模组说明把 CSB 写成高有效、VDD 写成 +5.0V；ST7567 手册为 CSB 低有效、
 * VDD 绝对最大 4.0V。驱动按 ST7567 手册/u8g2 实现，模组按 3.3V 供电。 */
#define DPS_ST7567_SPI                  SPI2
#define DPS_ST7567_SPI_CLK              RCC_PERIPH_CLK_SPI2
#define DPS_ST7567_SPI_AF               GPIO_AF0_SPI2
#define DPS_ST7567_SCK_PORT             GPIOB
#define DPS_ST7567_SCK_PIN              GPIO_PIN_8          /* PB8 / SPI2_SCK（AF0） */
#define DPS_ST7567_MOSI_PORT            GPIOB
#define DPS_ST7567_MOSI_PIN             GPIO_PIN_7          /* PB7 / SPI2_MOSI（AF0） */
#define DPS_ST7567_CSB_PORT             GPIOB
#define DPS_ST7567_CSB_PIN              GPIO_PIN_6          /* PB6 / 软件片选，低有效 */
#define DPS_ST7567_A0_PORT              GPIOA
#define DPS_ST7567_A0_PIN               GPIO_PIN_15         /* PA15 / 命令数据选择 */
#define DPS_ST7567_RST_PORT             GPIOB
#define DPS_ST7567_RST_PIN              GPIO_PIN_1          /* PB1 / 复位，低有效 */

/************************************************************************************************/
/*                          温度采集：GX1832 单总线（1-Wire / PA3）                             */
/************************************************************************************************/
/* U6 与 R23（10k 上拉）、C15 组成单总线温度传感器电路：
 *   数据脚 GX1832 接 PA3，单根开漏总线，靠外部 10k 上拉到 VCC_3.3V。
 *   主控板 2026-12-04 17:12 修订已把 U6.VCC/R23/C15 并入 VCC_3.3V，
 *   原先 VCC_3V3 悬空不供电的问题已关闭（原理图说明 0.1/12.1）。
 *
 * 协议与 DS18B20 兼容（CT1820/GX1832G）：SKIP ROM(0xCC) + CONVERT(0x44) /
 * READ SCRATCHPAD(0xBE)，12 位分辨率 0.0625 °C，转换时间最长 750 ms。
 * 2026-12-16 实测：NOPULL 时 PA3 恒为低（R23 外部上拉未生效，待核对焊接/料号），
 * 开内部上拉后总线空闲为高且器件正常应答；gx1832.c 因此启用 GPIOPU（板上 10k 若存在则并联）。
 * 时基用 rt_hw_us_delay()，单字节/复位脉冲期间关中断保护时序。
 * 本驱动由测量线程每 100 ms 调一次 sensor_temp_update()，用非阻塞状态机
 * （先发起转换、下次调用再读），不阻塞 750 ms。 */
#define DPS_TEMP_ONEWIRE_GPIO_CLK       RCC_PERIPH_CLK_GPIOA
#define DPS_TEMP_ONEWIRE_PORT           GPIOA
#define DPS_TEMP_ONEWIRE_PIN            GPIO_PIN_3          /* PA3 / GX1832 DIO */

/************************************************************************************************/
/*                              压力 ADC：JHM1400F（硬件 SPI1）                                 */
/************************************************************************************************/
/* 与主控板原理图一致（U3 jhm1400A）：
 *   PA4 = JHM1400_CS（R9 10k 上拉，普通 GPIO 软件片选，低有效）
 *   PA5 = JHM1400_SCK  (SPI1_SCK,  AF0)
 *   PA6 = JHM1400_MISO (SPI1_MISO, AF0，JHM SDO)
 *   PA7 = JHM1400_MOSI (SPI1_MOSI, AF0，JHM SDI)
 * 驱动轮询状态字的 BUSY 位等待转换完成；INT 不使用。
 * SPI 模式需与芯片 OTP 的 SPI_CPOL/SPI_CPHA 一致（默认 0/0）。 */
#define DPS_JHM1400_GPIO_CLK            RCC_PERIPH_CLK_GPIOA
#define DPS_JHM1400_SPI                 SPI1
#define DPS_JHM1400_SPI_CLK             RCC_PERIPH_CLK_SPI1
#define DPS_JHM1400_SPI_AF              GPIO_AF0_SPI1
#define DPS_JHM1400_SPI_PRESCALER       SPI_BAUDRATEPRESCALER_128  /* 48MHz/128 = 375kHz，手册上限 10MHz */
#define DPS_JHM1400_SPI_POLARITY        SPI_POLARITY_LOW
#define DPS_JHM1400_SPI_PHASE           SPI_PHASE_1EDGE

#define DPS_JHM1400_CSB_PORT            GPIOA
#define DPS_JHM1400_CSB_PIN             GPIO_PIN_4          /* PA4 / JHM1400_CS */
#define DPS_JHM1400_SCK_PORT            GPIOA
#define DPS_JHM1400_SCK_PIN             GPIO_PIN_5          /* PA5 / JHM1400_SCK */
#define DPS_JHM1400_MISO_PORT           GPIOA
#define DPS_JHM1400_MISO_PIN            GPIO_PIN_6          /* PA6 / JHM1400_MISO（JHM SDO） */
#define DPS_JHM1400_MOSI_PORT           GPIOA
#define DPS_JHM1400_MOSI_PIN            GPIO_PIN_7          /* PA7 / JHM1400_MOSI（JHM SDI） */

/* 退出 CYC 进入 NOR 的最长等待：CYC 最慢 1024 ms + 一次测量，取 2 s */
#define JHM1400_INIT_TIMEOUT_MS         (2000U)

/* 初始化末尾丢弃的读数个数（SDK 例程不丢；这里丢弃首帧，避免 AFE 刚上电的偏差进入测量） */
#define JHM1400_PREHEAT_SAMPLES         (1U)

/* OSR 编码（手册表 4-8）：000=128x 001=64x 010=32x 011=16x
 * 100=8x 101=4x 110=2x 111=1x。128x 单次电桥转换 69.6 ms，100 ms 采样周期内可完成。 */
#define JHM1400_OSR_P                   (0U)
#define JHM1400_OSR_T                   (0U)

/* JHM1400F 工作模式（编译期切换，改 JHM1400_WORK_MODE 即可）：
 *   NOR (0)：每次测量完成后自动深度休眠；最低功耗，但休眠时内部电路（含 VDDB）关闭，
 *            本板外部恒流源 U1 由 VDDB 供电，NOR 下每次唤醒后前端需重新建立；
 *   CMD (1)：行为同 NOR，但空闲时内部电路保持上电、不深度休眠（当前默认）；
 *   CYC (2)：按周期自动重复执行最后收到的测量命令；支持片内 IIR 滤波（见下面三个参数），
 *            读取时直接取最近一次周期结果，不再每次发送测量命令。
 * 注意：CYC 周期必须 >= 单次转换时间（OSR=128 约 69.6 ms），表 5-1 编码：
 *   000~111 -> 约 8/16/32/64/128/256/512/1024 ms，建议 MEAS_CYC >= 4（128 ms）。 */
#define JHM1400_MODE_NOR                (0U)
#define JHM1400_MODE_CMD                (1U)
#define JHM1400_MODE_CYC                (2U)
#ifndef JHM1400_WORK_MODE
#define JHM1400_WORK_MODE               JHM1400_MODE_CMD
#endif

/* CYC 模式参数（仅 JHM1400_WORK_MODE == JHM1400_MODE_CYC 时写入 SYS_CFG 0xEE）：
 *   TM_RATE[2:0]  bit[8:6]：测温频率，000=每周期都测，001=每2次…（表 5-2；用 0xAD 纯电桥时可不管）
 *   MEAS_CYC[2:0] bit[5:3]：周期编码，见上表（4 ≈ 128 ms）
 *   IIR_CO[2:0]   bit[2:0]：片内 IIR 系数（表 5-3）：000=关闭(1) 001=2 010=4 011=8 100+=16
 *                           IIR 越大带宽越低、噪声越小，但响应越慢 */
#define JHM1400_CYC_TM_RATE             (0U)
#define JHM1400_CYC_MEAS_CYC            (4U)
#define JHM1400_CYC_IIR_CO              (3U)

/* AFE 配置寄存器写入（对应 SDK 例程 JHM_press_temp_original 的 CMD_CFG1_REG/CMD_CFG2_REG）：
 *   默认值 0x261A/0x0840 取自 SDK 例程，只适合 SDK 的演示传感器；SDK 原文已注明
 *   “数据无意义，请按实际传感器定义”，上板前必须按实际桥式传感器的灵敏度/零点复核。
 *   改为 0 则不写 AFE，完全使用 OTP 中的工厂值。
 *   校准值模式（DPS_JHM1400_USE_CAL=1）必须保持 0：改 AFE 会使 OTP 校准系数失效。 */
#define JHM1400_AFE_CFG_WRITE           (1)
#define JHM1400_AFE_CFG1                (0x261AU)
#define JHM1400_AFE_CFG2                (0x0840U)

/************************************************************************************************/
/*                                 RS485：U5 SP3485E（半双工）                                   */
/************************************************************************************************/
/* 本版把收发器的 DE 与 /RE 并接，由 PA8 一个 GPIO 控制：
 *   高电平 = 发送（驱动器使能、接收器关闭）；
 *   低电平 = 接收（驱动器关闭、接收器使能）。
 * 发送完成后必须立即拉低，否则总线一直被占用；半双工本来也不能边发边收。
 * 驱动在 bsp_rs485.c（UART2 + 环形缓冲 + 半双工发送），协议在 app_modbus.c
 * （Modbus RTU 从站，寄存器表为草案 v0）；从站地址/波特率/校验复用 Adr/bot/Pty。 */
#define DPS_RS485_DE_PORT               GPIOA
#define DPS_RS485_DE_PIN                GPIO_PIN_8          /* PA8 / RS485_CTRL_DE_RE */
#define DPS_RS485_UART                 UART2
#define DPS_RS485_UART_CLK             RCC_PERIPH_CLK_UART2
#define DPS_RS485_AF                   GPIO_AF2_UART2
#define DPS_RS485_TX_PORT              GPIOA
#define DPS_RS485_TX_PIN               GPIO_PIN_9          /* PA9 / UART2_TX -> U5.D */
#define DPS_RS485_RX_PORT              GPIOA
#define DPS_RS485_RX_PIN               GPIO_PIN_10         /* PA10 / UART2_RX <- U5.R */

/************************************************************************************************/
/*                              调试串口 J3：UART1（仅登记引脚）                                */
/************************************************************************************************/
/* J3.2 = MCU_U1_RXD -> PA11（UART1_RX, AF1）；J3.3 = MCU_U1_TXD -> PA12（UART1_TX, AF1）。
 * 当前固件未使用该串口，需要时按此配置。 */
#define DPS_DBG_UART                    UART1
#define DPS_DBG_UART_CLK                RCC_PERIPH_CLK_UART1
#define DPS_DBG_UART_AF                 GPIO_AF1_UART1
#define DPS_DBG_UART_RX_PORT            GPIOA
#define DPS_DBG_UART_RX_PIN             GPIO_PIN_11         /* PA11 / MCU_U1_RXD */
#define DPS_DBG_UART_TX_PORT            GPIOA
#define DPS_DBG_UART_TX_PIN             GPIO_PIN_12         /* PA12 / MCU_U1_TXD */

#ifdef __cplusplus
}
#endif

#endif /* DPS_BOARD_H */
