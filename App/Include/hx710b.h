/************************************************************************************************/
/**
* @file               hx710b.h
* @author             Digital Pressure Switch Project
* @brief              HX710B 压力采集驱动（两线位操作：SCK=PF2，DOUT=PF1）。
*
*                     接口：DOUT 低表示一次转换就绪；拉低 SCK 后逐位送出 24 位补码数据，
*                     之后再补 1~3 个时钟脉冲，选择下一次转换的通道/增益（HX710 系列惯例）。
*
*                     就绪等待有两种实现，由 HX710B_USING_DOUT_EXTI 选择：
*                       =1：PF1 下降沿 EXTI 中断释放信号量，读取线程阻塞等待（默认）；
*                       =0：1ms 轮询 DOUT 电平（原实现，硬件电平未确认时可退回）。
*
**************************************************************************************************
* @attention
* 本仓库没有 HX710B 器件手册，以下参数按 HX710 系列通用时序实现，首次上板必须实测波形核对：
*   - 24 位 MSB-first、二进制补码；
*   - 第 25/26/27 个脉冲分别选择 下一次转换 = A/128、B/32、A/64；
*   - 10Hz/40Hz 输出速率由器件 RATE 引脚决定，本驱动只按最慢 10Hz 留 400ms 超时。
* 若实际器件不是该协议，只需改 hx710b.c 的移位/附加脉冲部分。
*
* 硬件风险（硬件连接说明第 9 节第 2 条）：
*   U2 的 DVDD/AVDD 与 DOUT/SCK 上拉均为 +5V，MCU 为 3.3V 供电；手册表 4-1 规定
*   VIN <= VDD+0.3V（约 3.6V），PF1 直接承受 5V 超出该限制。固件无法修正，
*   长期使用前必须由硬件确认（电平转换或 U2 改 3.3V 供电）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef HX710B_H
#define HX710B_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "dps_board.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 1=DOUT 下降沿中断+信号量；0=保留 1ms 轮询（PF1 的 5V 电平未确认时可一键退回）。
 * 两种实现共用 hx710b_read_raw() 的对外语义：timeout_ms=0 表示只查询一次。 */
#ifndef HX710B_USING_DOUT_EXTI
#define HX710B_USING_DOUT_EXTI          1
#endif

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  附加脉冲数：决定"下一次转换"的通道与增益
* @note   数值本身就是 24 位数据之后要补的脉冲个数。
*/
typedef enum
{
    HX710B_NEXT_A_GAIN128 = 1,  /* 25 个脉冲，通道 A，增益 128 */
    HX710B_NEXT_B_GAIN32  = 2,  /* 26 个脉冲，通道 B，增益 32  */
    HX710B_NEXT_A_GAIN64  = 3   /* 27 个脉冲，通道 A，增益 64  */
} hx710b_next_t;

/**
* @brief  驱动返回码
*/
typedef enum
{
    HX710B_OK = 0,
    HX710B_ERR_PARAM = -1,
    HX710B_ERR_TIMEOUT = -2
} hx710b_status_t;

/*-------------------------------------------functions------------------------------------------*/
void hx710b_init(void);
bool hx710b_is_ready(void);
int32_t hx710b_read_raw(int32_t *raw, hx710b_next_t next, uint32_t timeout_ms);
void hx710b_power_down(void);
void hx710b_power_up(void);

#if HX710B_USING_DOUT_EXTI
/* EXTI0_1_IRQHandler 调用：清中断挂起位并释放“转换完成”信号量 */
void hx710b_dout_falling_isr(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* HX710B_H */
