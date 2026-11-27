/************************************************************************************************/
/**
* @file               param.h
* @author             2088 Project
* @brief              产品参数（P1～P18 + 三点标定数据）的默认值、掉电保持与 Flash 读写接口。
*                     参数区位于 Flash 最后两页，A/B 双槽轮换保存，带序号与 CRC32 校验。
*                     参数定义依据 ../DOC/产品需求说明.md 第 4 节。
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

/* 三点标定点数：压力换算与标定菜单共用，避免 sensor 层包含 UI 头文件 */
#define PARAM_CAL_POINTS                (3U)

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  产品参数（对应说明书 P1～P18）+ 三点标定数据
* @note   P8 是“保存参数”命令，不属于持久化数据，映射为 param_save()，故本结构体不含 P8。
*         字段全部使用 int32_t，便于后续 UI 表达负值（如去皮）且 Flash 布局无填充字节。
*         修改字段顺序/类型会改变掉电存储格式，必须同时递增 param.c 中的 PARAM_VERSION。
*         param.c 会识别并迁移旧布局记录：
*           v1（17 个参数、84 B）→ 标定字段清零，设备回到未标定状态；
*           v2（v1 + 三点标定、108 B）→ 保留标定，仅 zero_offset 清零；
*           v3（v2 + P98 零点、112 B）→ 保留标定与零点，曲面模型字段清零；
*         当前各参数的范围、步长与非法值校验尚未定义（说明书未给出），由 UI/业务层补齐。
*         存储单位约定（业务层启用时确定，不改变结构布局，故未递增 PARAM_VERSION）：
*           P5/P6 为 0.01 个工程单位（0.01 MPa 或 0.01 t），P16 恒为 0.01 MPa，
*           P12 为千分比倍率（1000=1.0），P13 为 kg；阈值参数为 0 表示对应功能关闭。
*         末尾 6 个标定字段由 P99 菜单写入，压力单位为 0.01 MPa；有效性由 sensor 层按
*         “原始值单调 + 压力递增 + 跨度足够”推导，不单独存标志位（默认全 0 即无效）。
*         zero_offset 由 P98 菜单写入（单位 0.01 MPa），sensor_read() 换算后整体减去；
*         P99/P97/P96 新的标定完成时都会自动清零。P98 本身是动作项，不占用持久化字段编号。
*         最后 7 个字段（cal_model_*、cal_p_*、cal_t_*、cal_c[][]）是多点/温度补偿曲面模型：
*           - cal_model_m=0 或 cal_model_n=0 表示模型无效，压力换算回退三点分段线性；
*           - 有效时 m∈[2,3]、n∈[1,3]，系数为 IEEE-754 float，按归一化坐标存储；
*           - 由 P97 菜单（单温度）或 P96 经 app_cal 接口层（M×N 温度补偿）在设备端拟合；
*             P99 只写三点数据，两种标定数据独立存放，互不清除；P96 与 P97 共用这组模型
*             字段，后做的覆盖先做的。
*         这些都改变掉电布局，PARAM_VERSION 已递增到 4。
*/
typedef struct
{
    int32_t detect1_sensitivity;        /**< P1  检测 1 灵敏度（P9=0 时比例参数，阈值 = P1×0.0024 MPa；P9=1 时 kg） */
    int32_t detect2_sensitivity;        /**< P2  检测 2 灵敏度 */
    int32_t detect1_delay_s;            /**< P3  检测 1 延迟检测时间（秒） */
    int32_t detect2_delay_s;            /**< P4  检测 2 延迟检测时间（秒） */
    int32_t overload_upper;             /**< P5  超载压力上限，单位 0.01（P9=0 时 0.01 MPa，P9=1 时 0.01 t）；0=关闭 */
    int32_t overload_lower;             /**< P6  超载压力下限，单位同上；0=关闭 */
    int32_t alarm_auto_recover;         /**< P7  报警恢复：0=手动确认；1=自动恢复 */
    int32_t display_mode;               /**< P9  显示选择：0=压力 MPa；1=重量 t */
    int32_t cylinder_diameter_mm;       /**< P10 液压缸活塞直径（mm） */
    int32_t cylinder_count;             /**< P11 液压缸数量（支） */
    int32_t elevator_accel_ratio;       /**< P12 货梯加速比，千分比倍率（1000=1.0），见 app_measure.h */
    int32_t platform_weight;            /**< P13 去除货梯平台自身重量（kg） */
    int32_t reserved_p14;               /**< P14 系统保留参数 */
    int32_t reserved_p15;               /**< P15 系统保留参数 */
    int32_t limit_pressure;             /**< P16 极限压力，单位 0.01 MPa（不随 P9 改变）；0=关闭 */
    int32_t filter_time;                /**< P17 过滤波动积分时间（单位 20 ms） */
    int32_t relay_polarity;             /**< P18 继电器输出极性：0=常闭；1=常开 */
    int32_t cal_raw[PARAM_CAL_POINTS];  /**< 三点标定 ADC 原始值（有符号 24 位补码扩展） */
    int32_t cal_pressure[PARAM_CAL_POINTS]; /**< 三点标定压力，单位 0.01 MPa */
    int32_t zero_offset;                /**< P98 零点（DIFF），0.01 MPa；sensor_read 换算后减去 */

    /* 多点/温度补偿曲面模型（v4 追加）。cal_model_m=0 表示无效，换算回退三点分段线性。 */
    int32_t cal_model_m;                /**< 压力阶数（系数个数）2~3；0=无曲面模型 */
    int32_t cal_model_n;                /**< 温度阶数（系数个数）1~3；0=无曲面模型 */
    int32_t cal_p_center;               /**< 压力归一化中心，0.01 MPa */
    int32_t cal_p_half;                 /**< 压力归一化半宽，0.01 MPa，>0 */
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
