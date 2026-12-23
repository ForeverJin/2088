/************************************************************************************************/
/**
* @file               jhm1400.h
* @author             2088 Project
* @brief              JHM1400F 24 位桥式传感器信号调理 ADC 硬件 SPI1 驱动。
*
*                     接口与命令流程参考 `../DOC/JHM1400F_SDK/` 的两个例程（STM32 硬件 SPI）：
*                       - 基于STM32F105RBT6_JHM1400F 硬件SPI--读原始值_20230920/Src/jhm.c
*                       - 基于STM32F105RBT6_JHM1400F 硬件SPI--读校准后的值_20230920/Src/jhm.c
*                     本工程使用 CIU32F032 硬件 SPI1；具体引脚尚未确定，集中在 dps_board.h
*                     的“压力 ADC 方案二”一节（当前为 SPI1 默认引脚占位），确认硬件后只改宏。
*
*                     工作方式（由 dps_board.h 的 JHM1400_WORK_MODE 选择：NOR / CMD / CYC）：
*                       - 除 NOP(0xFA) 外，每条命令固定 3 字节：命令 + 2 个数据字节；
*                       - 命令执行后用 NOP 读回：首字节恒为 status，随后按命令返回数据；
*                       - 0xAD 返回 24 位补码原始电桥值（DPS_JHM1400_USE_CAL=0，默认）；
*                       - 0xAC 返回 20 位电桥 + 20 位温度（DPS_JHM1400_USE_CAL=1，
*                         需要芯片 OTP 已完成校准，驱动把电桥值左移 4 位后交给标定层）。
*
*                     单读者约定：只有测量线程访问 SPI1 总线；标定菜单只读 sensor 层的最近
*                     原始值快照，不直接调用本驱动。
*
**************************************************************************************************
* @attention
* 1. 毫秒级等待统一用 rt_thread_mdelay()，不裸自旋。
* 2. CSB 为普通 GPIO 推挽输出，空闲高；命令帧和读帧分别拉低 CSB，帧间等待 SPI BUSY 清零。
* 3. SPI 模式必须与芯片 OTP 的 SPI_CPOL/SPI_CPHA 一致；OTP 默认 0/0，
*    本驱动用模式 0（CPOL=0、CPHA=1EDGE），对应 dps_board.h 的 DPS_JHM1400_SPI_POLARITY/PHASE。
* 4. 器件资料：`../DOC/JHM1400F_SDK/JHM1400F_Datasheet.md`（SPI 时序 6.3 节、
*    命令集 6.5 节、状态字 6.4 节）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef JHM1400_H
#define JHM1400_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 命令字（数据手册表 6-4；0xFE 仅保留作调试探活，初始化流程不依赖） */
#define JHM1400_CMD_READ_OTP            (0x00U)     /* 0x00~0x1F，OTP 地址 */
#define JHM1400_CMD_START_NOR           (0xA8U)     /* 进入 NOR 模式 */
#define JHM1400_CMD_START_CMD           (0xA9U)     /* 进入 CMD 模式 */
#define JHM1400_CMD_START_CYC           (0xAAU)     /* 进入 CYC 模式 */
#define JHM1400_CMD_BT_MEAS             (0xACU)     /* 测电桥+温度，Data0 同时写 OSR */
#define JHM1400_CMD_B_MEAS              (0xADU)     /* 测电桥，返回 24 位原始值 */
#define JHM1400_CMD_T_MEAS              (0xAEU)     /* 测温度，返回 24 位原始值 */
#define JHM1400_CMD_SOFT_RESET          (0xBAU)     /* 软复位 */
#define JHM1400_CMD_SET_REG_SYS_CFG     (0xEEU)     /* 系统配置寄存器 */
#define JHM1400_CMD_SET_REG_AFE_CFG1    (0xEBU)     /* 模拟前端配置寄存器 1 */
#define JHM1400_CMD_SET_REG_AFE_CFG2    (0xECU)     /* 模拟前端配置寄存器 2 */
#define JHM1400_CMD_READ_PRODUCT_VER    (0xFEU)     /* 产品版本号（调试用） */
#define JHM1400_CMD_NOP                 (0xFAU)     /* SPI 专用读命令 */

/* SYS_CFG_REG 的 CAL_EN（bit11）：0=输出 ADC 原始值，1=输出补偿校准后的值 */
#define JHM1400_SYS_CFG_CAL_EN          (0x0800U)
/* SYS_CFG_REG 的 POWERON_EN（bit10）：0=测量完自动掉电，1=测量完不掉电 */
#define JHM1400_SYS_CFG_POWERON_EN      (0x0400U)

/* 状态字（数据手册表 6-3） */
#define JHM1400_STATUS_BUSY             (0x80U)     /* bit7：1=测量中 */
#define JHM1400_STATUS_MODE_MASK        (0x60U)     /* bit[6:5]：00 NOR / 01 CYC / 1x CMD */
#define JHM1400_STATUS_MODE_NOR         (0x00U)
#define JHM1400_STATUS_MODE_CYC         (0x20U)     /* bit[6:5]=01 */
#define JHM1400_STATUS_MODE_CMD         (0x40U)     /* bit6=1（1x）表示 CMD 模式 */
#define JHM1400_STATUS_CRC_ERR          (0x10U)     /* bit4：OTP CRC 失败；未写 OTP 时置 1 属正常 */
#define JHM1400_STATUS_CAL_EN           (0x08U)     /* bit3：校准计算已启用 */
#define JHM1400_STATUS_FIFO_MASK        (0x07U)

/* 读帧长度（首字节均为 status） */
#define JHM1400_B_RAW_FRAME_LEN         (4U)        /* status + 24 位原始电桥 */
#define JHM1400_CAL_FRAME_LEN           (6U)        /* status + 20 位电桥 + 20 位温度 */
#define JHM1400_VER_FRAME_LEN           (3U)        /* status + 16 位版本号 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  驱动返回码
*/
typedef enum
{
    JHM1400_OK = 0,
    JHM1400_ERR_PARAM = -1,                         /**< 参数为空 */
    JHM1400_ERR_TIMEOUT = -2,                       /**< 等待 BUSY 清零/模式切换超时 */
    JHM1400_ERR_COMM = -3                           /**< 通信异常（状态字一直为忙/全 1） */
} jhm1400_status_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 JHM1400F：配置 SPI1 与 CSB，切换工作模式，设置 OSR/AFE
* @param  timeout_ms 每步等待 BUSY 清零/模式切换的超时（ms）
* @retval JHM1400_OK 成功；JHM1400_ERR_TIMEOUT 等待超时；JHM1400_ERR_COMM 通信异常
* @note   流程对应 SDK 的 JHM_press_temp_original()：切模式（NOR/CMD/CYC，见
*         dps_board.h 的 JHM1400_WORK_MODE）→ 0xAC 写 OSR →
*         （校准模式）0xEE 置 CAL_EN → （原始模式）0xEB/0xEC 写 AFE → 丢弃首帧。
*         CYC 模式还会写 SYS_CFG（周期/IIR）并把测量命令作为最后一个命令使其自动重复。
*         须在调度器启动后调用（内部用 rt_thread_mdelay 等待）。
*/
jhm1400_status_t jhm1400_init(uint32_t timeout_ms);

/**
* @brief  触发一次测量并读取电桥值
* @param  raw        输出：原始电桥值
*                    - 原始模式：24 位补码符号扩展后的值；
*                    - 校准模式：20 位无符号 %FS 值左移 4 位（高 20 bit 有效）。
* @param  timeout_ms 等待转换完成的超时（ms），0 表示只查询一次不等待
* @retval JHM1400_OK / JHM1400_ERR_PARAM / JHM1400_ERR_TIMEOUT / JHM1400_ERR_COMM
* @note   仅测量线程调用。原始模式发 0xAD 读 4 字节；校准模式发 0xAC 读 6 字节，
*         温度字段按数据手册 4.3.1 未校准，直接丢弃。
*/
jhm1400_status_t jhm1400_read_raw(int32_t *raw, uint32_t timeout_ms);

/**
* @brief  设置输入放大倍数（文档 PGA，1~128）
* @param  pga        目标总增益（1~128），取最接近的 GAIN1×GAIN2×GAIN3 组合
* @param  timeout_ms 写寄存器后等待 ready 的超时（ms）
* @retval JHM1400_OK / JHM1400_ERR_TIMEOUT / JHM1400_ERR_COMM
* @note   仅在原始模式且允许写 AFE 配置（JHM1400_AFE_CFG_WRITE）时生效；
*         校准模式（DPS_JHM1400_USE_CAL=1）不改 AFE，直接返回 JHM1400_OK。
*         只能在测量线程调用（与 sensor_read 同一读者）。
*/
jhm1400_status_t jhm1400_set_gain(uint8_t pga, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* JHM1400_H */
