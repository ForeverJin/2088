/************************************************************************************************/
/**
* @file               app_modbus.h
* @author             2088 Project
* @brief              Modbus RTU 从站：帧解析、寄存器表、485 线程与 485 标定前端。
*
*                     分工：
*                       - bsp_rs485.c 只管 UART2 字节收发与 DE 方向；
*                       - 本模块判帧（最后一个字节后静默 ≥3.5 字符）、CRC、功能码、
*                         寄存器读写、参数落盘，以及通过 app_cal 的上位机标定流程。
*
*                     寄存器表是“草案 v0”（../DOC/Modbus寄存器表_2088_草案.md）：
*                     正式协议文档到位后只改 app_modbus.c 的 s_regs[]，引擎不用动。
*
**************************************************************************************************
* @attention
* 帧约定（沿用同平台 MiGan 从站的做法）：
*   - FC03/04 读、FC06 写单个、FC16 写多个；其它功能码 → 异常 01；
*   - 坏 CRC、地址不符 → 静默丢弃（不应答）；广播（地址 0）只执行写、不应答；
*   - 读未映射地址填 0；写未映射/只读 → 异常 02；数量/值越界 → 异常 03；
*   - 设备侧失败（未标定、标定忙、落盘失败）→ 异常 04；
*   - 参数写入事务式：FC06/FC16 校验（归一化 + 静态约束 + 标定互斥）后写 Flash 并回读成功才
*     替换 RAM，失败时 RAM 保持旧值；FC16 全部参数整帧一次提交（一帧只落盘一次），
*     任一失败整帧不生效；动作寄存器只允许 FC06，FC16 含动作寄存器整帧异常 03。
*
* 从站地址/波特率/校验复用菜单参数：Adr=地址 1~247，bot=波特率代号 0~7
* （0=1200、1=2400、2=4800、3=9600、4=19200、5=38400、6=57600、7=115200），
* Pty=0:NONE / 1:EVEN / 2:ODD（8 数据位 + 1 停止位，有校验时 UART 字长按 9 位配置，
* 需上板用真实 8E1/8O1 主站确认）。写这组寄存器成功后，应答先用旧配置发完，再切换
* （见 modbus_sync_config）。
*
* 485 标定前端（APP_CAL_OWNER_HOST）只做“设备自采”：上位机发命令、读进度；
* 拟合经 app_cal_fit_request() 交给菜单线程执行（拟合链约 500~604 B 栈，本线程只有 448 B）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef APP_MODBUS_H
#define APP_MODBUS_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <stdint.h>
#include <stdbool.h>

/*-------------------------------------------defines--------------------------------------------*/
#define APP_MODBUS_MAX_FRAME            (64U)       /* 与 bsp_rs485 接收环一致；超长帧丢弃 */
#define APP_MODBUS_MAX_RESPONSE         (48U)       /* 5 + 2×16 + 2，读数量上限 16 */
#define APP_MODBUS_MAX_READ_REGS        (16U)
#define APP_MODBUS_VERSION              (0x0100U)   /* 草案 v0：主版本.次版本 */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 Modbus 从站：按 Adr/bot/Pty 应用地址、波特率与校验
* @note   必须在 param_init() 之后、bsp_rs485_init() 之后、启动 485 线程之前调用。
*         编译开关 DPS_USING_RS485=0 时为空操作（485 线程仍创建，仅周期延时）。
*/
void app_modbus_init(void);

/**
* @brief  执行一轮 Modbus 从站服务：同步配置、推进标定、检查并处理一帧请求
* @retval 距下一轮的等待毫秒数；0 表示可以立即继续
* @note   不阻塞；等待由 main.c 的 485 线程按返回值执行。
*/
rt_uint32_t app_modbus_service(void);

/**
* @brief  处理一帧 Modbus RTU 请求（纯函数，不碰 UART）
* @param  req  请求帧（含 CRC）
* @param  len  请求长度
* @param  resp 应答缓冲（至少 APP_MODBUS_MAX_RESPONSE 字节）
* @retval uint16_t 应答长度；0 = 不应答（坏 CRC、地址不符、广播写、广播读）
* @note   供 485 线程与自检共用。
*/
uint16_t app_modbus_handle(const uint8_t *req, uint16_t len, uint8_t *resp);

#if defined(DPS_MODBUS_SELFTEST) && (DPS_MODBUS_SELFTEST != 0)
/**
* @brief  协议引擎自检：灌合成帧检查读写/异常/广播，不依赖 485 硬件
* @retval 无
* @note   不修改参数（只用越界写与广播失败用例）；结果打印到 RTT：modbus selftest: PASS/FAIL。
*/
void app_modbus_selftest(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* APP_MODBUS_H */
