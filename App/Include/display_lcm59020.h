/************************************************************************************************/
/**
* @file               display_lcm59020.h
* @author             2088 Project
* @brief              第一版显示后端：LCM59020 段码 LCD（HT1620，1/4 Duty、1/3 Bias）。
*
*                     本文件是“面板层”：负责 LCM59020 的段码表、数码管字符和语义图标到
*                     S/X 段的映射；底层时序由 ht1620.c 负责。应用代码应使用 display.h
*                     的通用接口，只有上板调试段码时才直接调用本文件的 lcm59020_* 接口。
*
*                     段码表依据 ../DOC/LCM59020_段码排布说明.md 第 6 节整理：
*                       - 数码管 D1~D5 为大号、D6~D8 为小号，共 8 位；
*                       - 数字段 A~G 的 COM 分布在大/小号之间不同，已在 .c 表内逐个映射；
*                       - X1~X21 为顶部弧形刻度，S1~S34 为状态/单位图标（见下方别名）。
*
* @attention
* 资料冲突：模组说明写 CS 高有效、RC 256K 时钟；HT1620 手册为 CS 低有效、32.768kHz 晶振。
* 底层按 HT1620 手册实现（CS 低有效，不发时钟源命令）；若实物 CS 经反相器，改 ht1620.c
* 的 HT1620_CS_ACTIVE_HIGH。COM1~COM4 按顺序对应 HT1620 COM0~COM3，上板整行错位时先核对。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef DISPLAY_LCM59020_H
#define DISPLAY_LCM59020_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdbool.h>
#include <rtthread.h>
#include "display.h"

#if DPS_DISPLAY_LCM59020

/*-------------------------------------------defines--------------------------------------------*/
#define LCM59020_SEG_COUNT              (32U)       /* HT1620 显示 RAM 地址数 */
#define LCM59020_COM_COUNT              (4U)        /* 1/4 Duty */
#define LCM59020_DIGIT_COUNT            (8U)        /* D1~D8 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  数码管位置（D1 为第 1 位，具体左/右顺序以面板丝印为准）
*/
typedef enum
{
    LCM59020_D1 = 0,            /* 大号 */
    LCM59020_D2,                /* 大号 */
    LCM59020_D3,                /* 大号 */
    LCM59020_D4,                /* 大号 */
    LCM59020_D5,                /* 大号 */
    LCM59020_D6,                /* 小号 */
    LCM59020_D7,                /* 小号 */
    LCM59020_D8,                /* 小号 */
    LCM59020_DIGIT_NUM
} lcm59020_digit_t;

/**
* @brief  面板原始符号编号（与 LCM59020 排布说明第 6/7 节的 Xn、Sn 一一对应）
* @note   X1~X21 为弧形刻度，S1~S34 为图标/单位；应用层请优先使用 display_icon_t/
*         display_unit_t，本枚举用于上板核对或特殊符号调试。
*/
typedef enum
{
    LCM59020_SYM_X1 = 0,
    LCM59020_SYM_X2,
    LCM59020_SYM_X3,
    LCM59020_SYM_X4,
    LCM59020_SYM_X5,
    LCM59020_SYM_X6,
    LCM59020_SYM_X7,
    LCM59020_SYM_X8,
    LCM59020_SYM_X9,
    LCM59020_SYM_X10,
    LCM59020_SYM_X11,
    LCM59020_SYM_X12,
    LCM59020_SYM_X13,
    LCM59020_SYM_X14,
    LCM59020_SYM_X15,
    LCM59020_SYM_X16,
    LCM59020_SYM_X17,
    LCM59020_SYM_X18,
    LCM59020_SYM_X19,
    LCM59020_SYM_X20,
    LCM59020_SYM_X21,
    LCM59020_SYM_S1,
    LCM59020_SYM_S2,
    LCM59020_SYM_S3,
    LCM59020_SYM_S4,
    LCM59020_SYM_S5,
    LCM59020_SYM_S6,
    LCM59020_SYM_S7,
    LCM59020_SYM_S8,
    LCM59020_SYM_S9,
    LCM59020_SYM_S10,
    LCM59020_SYM_S11,
    LCM59020_SYM_S12,
    LCM59020_SYM_S13,
    LCM59020_SYM_S14,
    LCM59020_SYM_S15,
    LCM59020_SYM_S16,
    LCM59020_SYM_S17,
    LCM59020_SYM_S18,
    LCM59020_SYM_S19,
    LCM59020_SYM_S20,
    LCM59020_SYM_S21,
    LCM59020_SYM_S22,
    LCM59020_SYM_S23,
    LCM59020_SYM_S24,
    LCM59020_SYM_S25,
    LCM59020_SYM_S26,
    LCM59020_SYM_S27,
    LCM59020_SYM_S28,
    LCM59020_SYM_S29,
    LCM59020_SYM_S30,
    LCM59020_SYM_S31,
    LCM59020_SYM_S32,
    LCM59020_SYM_S33,
    LCM59020_SYM_S34,
    LCM59020_SYM_NUM
} lcm59020_symbol_t;

/* 单位图标（排布说明 7.2 节）。mmH2O / MPa 由多个 S 段拼成，需同时点亮。 */
#define LCM59020_SYM_MA                 LCM59020_SYM_S19    /* mA */
#define LCM59020_SYM_PERCENT            LCM59020_SYM_S20    /* % */
#define LCM59020_SYM_KPA                LCM59020_SYM_S21    /* kPa */
#define LCM59020_SYM_CELSIUS            LCM59020_SYM_S25    /* ℃ */
#define LCM59020_SYM_KGF_CM2            LCM59020_SYM_S26    /* kgf/cm² */
#define LCM59020_SYM_MMH2O_1            LCM59020_SYM_S27    /* mmH2O 第 1 段 */
#define LCM59020_SYM_MMH2O_2            LCM59020_SYM_S28    /* mmH2O 第 2 段 */
#define LCM59020_SYM_MMH2O_3            LCM59020_SYM_S29    /* mmH2O 第 3 段 */
#define LCM59020_SYM_PSI                LCM59020_SYM_S30    /* psi */
#define LCM59020_SYM_BAR                LCM59020_SYM_S31    /* bar */
#define LCM59020_SYM_MMHG               LCM59020_SYM_S32    /* mmHg */
#define LCM59020_SYM_MPA_1              LCM59020_SYM_S33    /* MPa 第 1 段 */
#define LCM59020_SYM_MPA_2              LCM59020_SYM_S34    /* MPa 第 2 段 */

/* 其它常用图标 */
#define LCM59020_SYM_WARNING            LCM59020_SYM_S1     /* 警示三角 */
#define LCM59020_SYM_CLOCK              LCM59020_SYM_S7     /* 时钟/秒表 */
#define LCM59020_SYM_BATTERY            LCM59020_SYM_S8     /* 电池外框 */
#define LCM59020_SYM_BATTERY_1          LCM59020_SYM_S9     /* 电量格 1 */
#define LCM59020_SYM_BATTERY_2          LCM59020_SYM_S10    /* 电量格 2 */
#define LCM59020_SYM_BATTERY_3          LCM59020_SYM_S11    /* 电量格 3 */
#define LCM59020_SYM_TRIANGLE_UP        LCM59020_SYM_S12
#define LCM59020_SYM_TRIANGLE_MID       LCM59020_SYM_S13
#define LCM59020_SYM_TRIANGLE_DOWN      LCM59020_SYM_S14

/* D1~D4 的负号/小数点位（排布说明 7.2 节 S15~S18）。D5~D8 无独立点位。 */
#define LCM59020_SYM_MARK_D1            LCM59020_SYM_S15
#define LCM59020_SYM_MARK_D2            LCM59020_SYM_S16
#define LCM59020_SYM_MARK_D3            LCM59020_SYM_S17
#define LCM59020_SYM_MARK_D4            LCM59020_SYM_S18

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  清空段码影子 RAM（不影响屏幕，需再调用 lcm59020_flush()）
*/
void lcm59020_clear(void);

/**
* @brief  把影子 RAM 整帧写入 HT1620
*/
void lcm59020_flush(void);

/**
* @brief  直接设置/清除一个显示点（上板核对段码用）
* @param  seg SEG 线号 0~31
* @param  com COM 序号 0~3（对应模组 COM1~COM4）
* @param  on  true=点亮
*/
void lcm59020_set_bit(uint8_t seg, uint8_t com, bool on);

/**
* @brief  读取影子 RAM 中的一个显示点
* @param  seg SEG 线号 0~31
* @param  com COM 序号 0~3
* @retval true=点亮；越界返回 false
*/
bool lcm59020_get_bit(uint8_t seg, uint8_t com);

/**
* @brief  设置/清除一个原始符号（X1~X21、S1~S34）
* @param  sym 符号编号
* @param  on  true=点亮
*/
void lcm59020_set_symbol(lcm59020_symbol_t sym, bool on);

/**
* @brief  设置/清除 D1~D4 的负号/小数点位
* @param  pos D1~D4 的位置（0~3）
* @param  on  true=点亮
*/
void lcm59020_set_mark(uint8_t pos, bool on);

/**
* @brief  在指定数码管上显示一个字符（面板原始接口）
* @param  pos 数码管位置（0~7）
* @param  ch  支持 0~9、A/a、b/B、C、c、d/D、E、F、H、h、L、P、r、t、U/u、'-'、空格
* @note   只改影子 RAM，需 lcm59020_flush() 生效。
*/
void lcm59020_show_char(uint8_t pos, char ch);

/**
* @brief  段码全量测试图：显示 12345678 并点亮全部 X/S 符号
* @note   用于核对段码映射/COM 行序，正式产品不要调用。
*/
void lcm59020_test_pattern(void);

#endif /* DPS_DISPLAY_LCM59020 */

#ifdef __cplusplus
}
#endif

#endif /* DISPLAY_LCM59020_H */
