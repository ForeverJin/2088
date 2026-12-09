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
* - 需要外部上拉；不要开内部上拉（并联会改变上升沿）。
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

/* 是否校验 scratchpad 第 9 字节的 Dallas CRC8。
 * DS18B20/GX1832G 兼容器件应支持；若实测该字节恒为 0xFF/0x00（部分兼容料号），
 * 可把本宏改为 0，退回“全 0/全 FF + 温度范围”检查。 */
#ifndef GX1832_VERIFY_CRC
#define GX1832_VERIFY_CRC               (1)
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
