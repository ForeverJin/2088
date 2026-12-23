/************************************************************************************************/
/**
* @file               param.h
* @author             2088 Project
* @brief              产品参数的默认值、掉电保持与 Flash 读写接口。
*                     参数区位于 Flash 最后两页，A/B 双槽轮换保存，带序号与 CRC32 校验。
*                     菜单按《BS-9Y 按键调试说明书》分为普通/高级/生产三级，字段与文档菜单项
*                     一一对应；重量换算参数已删除。
*
**************************************************************************************************
* @attention
* Flash 布局：
*   0x08000000 ~ 0x0800FBFF  应用代码（工程 IROM 已收缩为 0xFC00）
*   0x0800FC00 ~ 0x0800FDFF  参数槽 A（512 B）
*   0x0800FE00 ~ 0x0800FFFF  参数槽 B（512 B）
* 整片擦除会清掉参数；Keil 普通下载只擦除被编程的扇区，参数会保留。
*
* 使用约定：
*   1. 上电在 main() 中调用 param_init()，之后用 param_get() 访问 RAM 工作副本。
*   2. 修改工作副本后调用 param_save() 持久化。
*   3. param_save()/param_factory_reset() 是同步阻塞 Flash 操作，不可在中断中调用，
*      也不可被多个线程并发调用（param.c 内部有静态互斥量串行化）。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef PARAM_H
#define PARAM_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include "std.h"

/*-------------------------------------------defines--------------------------------------------*/
/* 参数区：64 KB Flash 的最后两页，页大小 512 B */
#define PARAM_FLASH_BASE                (FLASH_MEM_BASE + 0x0000FC00UL)
#define PARAM_FLASH_PAGE_SIZE           (0x200UL)
#define PARAM_SLOT_A_ADDR               (PARAM_FLASH_BASE)
#define PARAM_SLOT_B_ADDR               (PARAM_FLASH_BASE + PARAM_FLASH_PAGE_SIZE)

/* 压力单位代码（文档 Unt，0~10，共 11 种）。
 * 内部存储与计算统一为 kPa；这些代码只用于面板显示与 485 参数。
 * 顺序必须与 app_measure.c 的 s_unit_factors[] 一致。 */
#define PARAM_UNIT_MPA                  (0)     /* MPa */
#define PARAM_UNIT_KPA                  (1)     /* kPa */
#define PARAM_UNIT_PA                   (2)     /* Pa */
#define PARAM_UNIT_BAR                  (3)     /* bar */
#define PARAM_UNIT_MBAR                 (4)     /* mbar */
#define PARAM_UNIT_PSI                  (5)     /* psi */
#define PARAM_UNIT_MH2O                 (6)     /* mH2O */
#define PARAM_UNIT_MMH2O                (7)     /* mmH2O */
#define PARAM_UNIT_KGF_CM2              (8)     /* kgf/cm2 */
#define PARAM_UNIT_M                    (9)     /* m（水柱） */
#define PARAM_UNIT_MM                   (10)    /* mm（水柱） */
#define PARAM_UNIT_COUNT                (11U)

/* 显示小数位（文档 dot，0~4） */
#define PARAM_DECIMAL_MIN               (0)
#define PARAM_DECIMAL_MAX               (4)
#define PARAM_DECIMAL_DEFAULT           (2)

/* 485 波特率档（文档 bot，显示实际波特率） */
#define PARAM_BAUD_COUNT                (8U)
#define PARAM_BAUD_DEFAULT_CODE         (3U)    /* 9600 */
#define PARAM_BAUD_1200_CODE           (0U)
#define PARAM_BAUD_115200_CODE          (7U)

/* 485 校验位（文档 Pty） */
#define PARAM_PARITY_NONE               (0)
#define PARAM_PARITY_EVEN               (1)
#define PARAM_PARITY_ODD                (2)

/* 显示模式（文档 SHO） */
#define PARAM_SHO_PV                    (0)
#define PARAM_SHO_PERCENT               (1)
#define PARAM_SHO_ALTERNATE             (2)

/* 滤波档位（文档 FIL） */
#define PARAM_FILTER_LOW                (0)
#define PARAM_FILTER_MID                (1)
#define PARAM_FILTER_HIGH               (2)

/* 大小端（文档 LAg） */
#define PARAM_ENDIAN_BIG                (0)
#define PARAM_ENDIAN_LITTLE             (1)

/* 标定压力点数（文档 LIn） */
#define PARAM_CAL_POINTS_MIN            (2)
#define PARAM_CAL_POINTS_MAX            (5)

/* 零点补偿备份（PV 清零 RESET 用） */
#define PARAM_ZERO_BACKUP_MAX           (1)

/* 灵敏度系数 COE：0.0001~1.9999，按 ×10000 存整数（1~19999） */
#define PARAM_COEFF_X10000_MIN          (1)
#define PARAM_COEFF_X10000_MAX          (19999)
#define PARAM_COEFF_X10000_ONE          (10000)

/* 零满屏蔽 ZrO：0.00~1.00%，按 0.01% 存整数（0~100） */
#define PARAM_ZERO_SUPPRESS_MAX         (100)

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  产品参数（文档三级菜单字段 + 零点 + 标定模型）
* @note   字段全部使用 int32_t（系数按 ×10000 定点），便于 Flash 布局无填充字节；
*         修改字段顺序/类型会改变掉电存储格式，必须同时递增 param.c 中的 PARAM_VERSION。
*         rSt 是菜单里的临时选项，不在此结构体中；End 也不是持久化字段。
*         zero_offset 是 PV 清零（或标定完成时清零）使用的零点（kPa）；
*         zero_offset_backup 保存上一次清零前的零点，供 PV 清零的 RESET 恢复。
*         末尾 cal_* 是多点/温度补偿曲面模型：cal_model_m=0 表示模型无效。
*/
typedef struct
{
    /* 普通用户菜单 */
    int32_t slave_addr;                 /**< Adr 485 从站地址 1~247 */
    int32_t baud_code;                  /**< bot 波特率档 0~7（1200~115200） */
    int32_t parity;                     /**< Pty 0=NONE 1=EVEN 2=ODD */
    int32_t user_unit;                  /**< Unt 用户单位 0~10（PARAM_UNIT_*） */
    int32_t user_dot;                   /**< dot 用户小数位 0~4 */
    int32_t display_sho;                /**< SHO 显示模式 0=PV 1=% 2=交替 */

    /* 高级用户菜单 */
    int32_t alarm_enable;               /**< dAL 超量程报警 0/1 */
    int32_t offset;                     /**< oFS 显示偏移，kPa */
    int32_t coeff_x10000;               /**< COE 灵敏度修正系数 ×10000（10000=1.0000） */
    int32_t filter_level;               /**< FIL 滤波档 0=低 1=中 2=高 */
    int32_t endianness;                 /**< LAg 测量输出字节序 0=大端 1=小端 */

    /* 生产调试菜单 */
    int32_t prod_id;                    /**< dAt 生产编号 0~99999 */
    int32_t factory_unit;               /**< Unt 工厂单位 0~10 */
    int32_t factory_dot;                /**< dot 工厂小数位 0~4 */
    int32_t range_low;                  /**< dPL 标定量程下限，kPa */
    int32_t range_high;                 /**< dPH 标定量程上限，kPa */
    int32_t pga;                        /**< PGA 输入放大倍数 1~128 */
    int32_t cal_point_count;            /**< LIn 校正点数 2/3/5 */
    int32_t cal_point_pressure[PARAM_CAL_POINTS_MAX]; /**< AdL/Ad1~Ad3/AdH 各点压力，kPa */
    int32_t range_out_low;              /**< bSL 变送器量程下限，kPa */
    int32_t range_out_high;             /**< bSH 变送器量程上限，kPa */
    int32_t zero_suppress;              /**< ZrO 零满屏蔽系数，0.01%（0~100） */

    /* 零点 / PV 清零 */
    int32_t zero_offset;                /**< 当前零点补偿，kPa；sensor_read 换算后减去 */
    int32_t zero_offset_backup;         /**< 清零前的零点，kPa（RESET 用） */
    int32_t zero_backup_valid;          /**< 备份是否有效 0/1 */

    /* 多点/温度补偿曲面模型 */
    int32_t cal_model_m;                /**< 压力阶数 2~3；0=无曲面模型 */
    int32_t cal_model_n;                /**< 温度阶数 1~3；0=无曲面模型 */
    int32_t cal_p_center;               /**< 压力归一化中心，kPa */
    int32_t cal_p_half;                 /**< 压力归一化半宽，kPa，>0 */
    int32_t cal_t_center;               /**< 温度归一化中心，0.1 ℃ */
    int32_t cal_t_half;                 /**< 温度归一化半宽，0.1 ℃，>0 */
    float   cal_c[3][3];                /**< 曲面系数 c[a][b]（IEEE-754，归一化坐标） */
} dps_param_t;

/**
* @brief  参数模块返回状态
*/
typedef enum
{
    PARAM_OK            = 0,            /**< 成功 */
    PARAM_ERR_FLASH     = -1,           /**< Flash 解锁/擦除/编程失败 */
    PARAM_ERR_VERIFY    = -2,           /**< 写入后回读校验失败 */
    PARAM_ERR_NO_DATA   = -3            /**< 两个参数槽都没有合法记录 */
} param_status_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  参数模块初始化：加载合法记录；无合法记录时加载默认值并写入 Flash
* @retval PARAM_OK        参数已就绪（来自 Flash 或默认值已成功保存）
* @retval PARAM_ERR_FLASH 默认值写入失败（RAM 中仍是默认值，可继续运行）
* @retval PARAM_ERR_VERIFY 默认值写入后校验失败（RAM 中仍是默认值，可继续运行）
* @note   必须在调度器启动后、业务线程使用参数之前调用；不可在中断中调用。
*/
param_status_t param_init(void);

/**
* @brief  从 Flash 重新加载参数，丢弃 RAM 中的未保存修改
* @retval PARAM_OK        加载成功
* @retval PARAM_ERR_NO_DATA 两槽均无合法记录（RAM 保持不变）
*/
param_status_t param_load(void);

/**
* @brief  把当前 RAM 参数保存到 Flash
* @retval PARAM_OK        保存并回读校验成功
* @retval PARAM_ERR_FLASH Flash 擦除/编程失败
* @retval PARAM_ERR_VERIFY 回读校验失败
* @note   写入非活动槽实现掉电保护；同步阻塞约 3～5 ms，不可在中断中调用。
*         调用前必须先执行 param_init()，否则会保存上电初值。
*/
param_status_t param_save(void);

/**
* @brief  恢复出厂默认参数并立即保存
* @retval 同 param_save()
*/
param_status_t param_factory_reset(void);

/**
* @brief  获取 RAM 工作副本
* @retval 参数结构体指针（始终非空；修改后需调用 param_save() 持久化）
* @note   param_init() 之前返回的是零初始化内容，不应在初始化前使用。
*/
dps_param_t *param_get(void);

/**
* @brief  获取默认参数表
* @retval 指向只读默认参数表的指针
*/
const dps_param_t *param_defaults(void);

/**
* @brief  当前 RAM 参数是否等于默认值
* @retval true=与默认表完全一致
*/
bool param_is_default(void);

#ifdef __cplusplus
}
#endif

#endif /* PARAM_H */
