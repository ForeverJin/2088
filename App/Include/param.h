/************************************************************************************************/
/**
* @file               param.h
* @author             2088 Project
* @brief              产品参数（P1、P2、P9～P15、P17 + 标定模型）的默认值、掉电保持与 Flash 读写接口。
*                     参数区位于 Flash 最后两页，A/B 双槽轮换保存，带序号与 CRC32 校验。
*                     参数定义依据 ../DOC/产品需求说明.md 第 4 节。
*
**************************************************************************************************
* @attention
* Flash 布局（完整分区表见 ../../Bootloader/Include/bl_layout.h）：
*   0x08000000 ~ 0x08001FFF  Bootloader + 启动记录（8 KB）
*   0x08002000 ~ 0x0800FBFF  应用代码（工程 IROM = 0x08002000，大小 0xDC00）
*   0x0800FC00 ~ 0x0800FDFF  参数槽 A（512 B）
*   0x0800FE00 ~ 0x0800FFFF  参数槽 B（512 B）
* 整片擦除会清掉参数和启动记录；Keil 普通下载只擦除被编程的扇区，参数会保留。
*
* 使用约定：
*   1. 上电在 main() 中调用 param_init()，之后用 param_get() 访问 RAM 工作副本。
*   2. 修改工作副本后调用 param_save() 持久化（对应说明书 P8=1 的保存动作）。
*   3. param_save()/param_factory_reset() 是同步阻塞 Flash 操作，不可在中断中调用，
*      也不可被多个线程并发调用（当前设计为 UI/主线程单写者）。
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

/* P1 压力单位代码：菜单直接显示代码值。
 * 压力内部存储与计算统一为 kPa（1 kPa = 0.001 MPa），P1 只影响面板显示时的换算与单位图标（见 app_measure.c）。
 * mmH2O 的面板主值最多显示到 99999（5 位，约 0.98 MPa），超出后钳位；
 * kgf/cm²、bar、mmHg 等其余玻璃单位暂不开放（P1 只保留这 4 种）。 */
#define PARAM_UNIT_MPA                  (0)
#define PARAM_UNIT_KPA                  (1)
#define PARAM_UNIT_MMH2O                (2)
#define PARAM_UNIT_PSI                  (3)
#define PARAM_UNIT_COUNT                (4U)

/* P2 面板显示小数位（0~2）：压力页和重量页都按它格式化。
 * 小数位越多，面板主值（5 位）能表示的量程越小（kPa/psi/mmH2O 设 1~2 位时会钳在 99999）。 */
#define PARAM_DECIMAL_MIN               (0)
#define PARAM_DECIMAL_MAX               (2)
#define PARAM_DECIMAL_DEFAULT           (PARAM_DECIMAL_MAX)

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  产品参数（P1、P2、P9～P15、P17）+ 零点与标定模型
* @note   P8 是“保存参数”命令，不属于持久化数据，映射为 param_save()，故本结构体不含 P8。
*         P4～P7（检测延迟、超载上下限、报警恢复）、P16（极限压力）与 P18（继电器极性）
*         已随光耦输入、继电器输出和报警逻辑一并删除，参数编号保持原说明书编号不变，
*         因此编号不连续。P1 是面板压力单位、P2 是面板显示小数位，
*         两者都只影响显示，不影响内部 kPa 存储值与 485 寄存器。
*         字段全部使用 int32_t，便于后续 UI 表达负值（如去皮）且 Flash 布局无填充字节。
*         修改字段顺序/类型会改变掉电存储格式，必须同时递增 param.c 中的 PARAM_VERSION。
*         只支持当前布局：magic/version/size 不符的记录视为无效，回落默认值并重写
*         （开发阶段不保留旧布局迁移路径）。
*         当前各参数的范围、步长与非法值校验尚未定义（说明书未给出），由 UI/业务层补齐。
*         存储单位约定：P12 为千分比倍率（1000=1.0），P13 为 kg。
*         zero_offset 是零点补偿（P3 手动输入 / P98 自动采集，单位 kPa），sensor_read() 换算后整体减去；
*         P97/P96 新的标定完成时自动清零。P98 本身是动作项，不占用持久化字段编号。
*         末尾 7 个字段（cal_model_*、cal_p_*、cal_t_*、cal_c[][]）是多点/温度补偿曲面模型：
*           - cal_model_m=0 或 cal_model_n=0 表示模型无效，设备呈“未标定”状态；
*           - 有效时 m∈[2,3]、n∈[1,3]，系数为 IEEE-754 float，按归一化坐标存储；
*           - 由 P97 菜单（单温度）或 P96 经 app_cal 接口层（M×N 温度补偿）在设备端拟合；
*             P96 与 P97 共用这组模型字段，后做的覆盖先做的。
*         PARAM_VERSION 当前为 10（v10 删除三点标定数组 cal_raw[]/cal_pressure[]）。
*/
typedef struct
{
    int32_t pressure_unit;              /**< P1  面板压力单位：0=MPa 1=kPa 2=mmH2O 3=psi，只影响显示 */
    int32_t decimal_point;              /**< P2  面板显示小数位 0~2（压力和重量页共用），只影响显示 */
    int32_t display_mode;               /**< P9  显示选择：0=压力 MPa；1=重量 t */
    int32_t cylinder_diameter_mm;       /**< P10 液压缸活塞直径（mm） */
    int32_t cylinder_count;             /**< P11 液压缸数量（支） */
    int32_t elevator_accel_ratio;       /**< P12 货梯加速比，千分比倍率（1000=1.0），见 app_measure.h */
    int32_t platform_weight;            /**< P13 去除货梯平台自身重量（kg） */
    int32_t reserved_p14;               /**< P14 系统保留参数 */
    int32_t reserved_p15;               /**< P15 系统保留参数 */
    int32_t filter_time;                /**< P17 过滤波动积分时间（单位 20 ms） */
    int32_t zero_offset;                /**< P3/P98 零点补偿（DIFF），kPa；sensor_read 换算后减去 */

    /* 多点/温度补偿曲面模型。cal_model_m=0 表示无效，设备呈“未标定”状态。 */
    int32_t cal_model_m;                /**< 压力阶数（系数个数）2~3；0=无曲面模型 */
    int32_t cal_model_n;                /**< 温度阶数（系数个数）1~3；0=无曲面模型 */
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
* @brief  把当前 RAM 参数保存到 Flash（对应 P8=1 保存全部参数）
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
