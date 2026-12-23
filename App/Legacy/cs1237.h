/************************************************************************************************/
/**
* @file               cs1237.h
* @author             2088 Project
* @brief              CS1237 24 位压力 ADC 两线位操作驱动（SCLK=PF2，DRDY/DOUT=PF1）。
*
*                     接口时序（CS1237 规格书 2.6.4~2.6.6）：
*                       - DRDY/DOUT 为低表示一次转换完成；
*                       - 第 1 个 SCLK 上升沿输出 MSB，24 个脉冲读出 24 位补码；
*                       - 第 25/26 个脉冲输出寄存器写状态，第 27 个脉冲把 DOUT 拉高，
*                         结束本次读周期。
*
*                     本驱动不做寄存器配置，使用芯片 POR 默认值：
*                       PGA=128、输出速率 10 Hz、差分通道 A、内部 REF 输出开启。
*                     需要改增益/速率时，按规格书 2.6.7 的 46 时钟配置时序扩展；
*                     参考实现见同级目录 Pressuer_4G_Arm 工程的
*                     project/source/halware/src/CS1237.c。
*
*                     就绪等待有两种实现，由 CS1237_USING_DOUT_EXTI 选择：
*                       =1：PF1 下降沿 EXTI 中断释放信号量，读取线程阻塞等待（默认）；
*                       =0：1ms 轮询 DOUT 电平（EXTI 不可用时可退回）。
*
**************************************************************************************************
* @attention
* 1. 不使用 std_delayus()：它改写 SysTick 装载值会破坏 RT-Thread 1ms 节拍。
*    SCLK 的亚微秒电平保持统一用 board.c 的 rt_hw_us_delay()。
* 2. 读数据期间 DOUT 是数据线，1→0 会产生下降沿；读前必须关闭 EXTI 下降沿触发，
*    读完清挂起位后再打开，否则数据位会被误判为“转换完成”。
* 3. CS1237 为 3.3V 数字接口器件；若硬件把 VDD/上拉接到 5V，PF1/PF2 会超出手册
*    输入上限（VDD+0.3V），需硬件确认后再长期使用。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef CS1237_H
#define CS1237_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 1=DOUT 下降沿中断+信号量；0=1ms 轮询（EXTI 不可用时可一键退回）。
 * 两种实现共用 cs1237_read_raw() 的对外语义：timeout_ms=0 表示只查询一次。 */
#ifndef CS1237_USING_DOUT_EXTI
#define CS1237_USING_DOUT_EXTI          1
#endif

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  驱动返回码
*/
typedef enum
{
    CS1237_OK = 0,
    CS1237_ERR_PARAM = -1,
    CS1237_ERR_TIMEOUT = -2
} cs1237_status_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 CS1237：SCLK 输出低、DOUT 输入上拉，按需配置下降沿 EXTI 与 NVIC
* @retval 无
* @note   由 sensor_cs1237.c 的后端 init 调用；须在板级 I/O 初始化之后、测量线程之前。
*/
void cs1237_init(void);

/**
* @brief  DOUT 是否已经输出低电平（一次转换完成）
* @retval true=就绪，false=转换中
*/
bool cs1237_is_ready(void);

/**
* @brief  读取一次原始转换值
* @param  raw        输出：24 位补码符号扩展后的原始值
* @param  timeout_ms 等待就绪的超时时间（ms），0 = 不等待（非阻塞查询）
* @retval CS1237_OK 成功；CS1237_ERR_PARAM 参数错误；CS1237_ERR_TIMEOUT 未就绪
*/
int32_t cs1237_read_raw(int32_t *raw, uint32_t timeout_ms);

#if CS1237_USING_DOUT_EXTI
/**
* @brief  DOUT 下降沿中断处理（由 EXTI0_1_IRQHandler 调用）
* @retval 无
* @note   ISR 只清挂起位并释放“转换完成”令牌，不读数据、不延时。
*/
void cs1237_dout_falling_isr(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* CS1237_H */
