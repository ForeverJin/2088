/************************************************************************************************/
/**
* @file               gx1832.h
* @author             2088 Project
* @brief              GX1832（CT1820/GX1832G）单总线温度传感器驱动，DS18B20 兼容。
*
*                     硬件：PA3 单根开漏总线，外部 10k 上拉到 VCC_3V3（见 dps_board.h）。
*                     协议：SKIP ROM(0xCC) + CONVERT T(0x44) / READ SCRATCHPAD(0xBE)，
*                     12 位分辨率 0.0625 °C，转换时间最长 750 ms。
*
*                     用法（非阻塞）：
*                       gx1832_init();
*                       gx1832_start_convert();             // 发起转换
*                       ...等待 >= GX1832_CONV_MS...
*                       gx1832_read_temp(&t_01c);           // 读温度（0.1 °C）
*
* @attention
* - 位操作用 rt_hw_us_delay()，单字节/复位脉冲期间关中断，避免 SysTick 打断 1-Wire 时隙。
* - PA3 开漏输出并开启内部上拉：2026-12-16 实测该板 NOPULL 时 PA3 恒低（R23 外部上拉
*   未生效），开内部上拉后总线空闲为高、GX1832 正常应答；外部 10k 存在时并联无碍。
* - 若 U6 的 VCC_3V3 与全板 VCC_3.3V 未连通（原理图说明 12.1），读写会失败。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef GX1832_H
#define GX1832_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <stdint.h>

/*-------------------------------------------defines--------------------------------------------*/
#define GX1832_CONV_MS                  (800U)      /* 12 位转换最长 750 ms，留 50 ms 余量 */

/* 是否读取完整 9 字节 scratchpad 并校验第 9 字节的 Dallas CRC8。
 * 2026-12-16 实测板上 GX1832 只返回前 5 字节有效数据（温度 LSB/MSB、TH、TL、配置），
 * 第 6~8 字节读回 0xFF，CRC 字节也恒为 0xFF，不能做 CRC 校验；默认 0 时只读温度
 * 所需的 2 字节。若换用完整兼容 DS18B20 的料号，可改为 1。 */
#ifndef GX1832_VERIFY_CRC
#define GX1832_VERIFY_CRC               (0)
#endif

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化 GX1832 引脚（PA3 开漏输出，释放总线为高）
* @retval 无
*/
void gx1832_init(void);

/**
* @brief  发起一次温度转换（SKIP ROM + CONVERT T）
* @retval true=总线有器件应答；false=无应答/总线异常
* @note   返回后需等待 ≥ GX1832_CONV_MS 再调用 gx1832_read_temp()。
*/
bool gx1832_start_convert(void);

/**
* @brief  读 scratchpad 并换算温度
* @param  t_01c 输出：温度，0.1 °C
* @retval true=CRC 正确且温度在 −55~125 °C；false=无应答/CRC 错/超范围
*/
bool gx1832_read_temp(int32_t *t_01c);

#ifdef __cplusplus
}
#endif

#endif /* GX1832_H */
