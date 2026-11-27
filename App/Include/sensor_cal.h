/************************************************************************************************/
/**
* @file               sensor_cal.h
* @author             2088 Project
* @brief              多点标定与温度补偿标定算法（两阶段最小二乘 + 曲面反解）。
*
*                     本模块只做数学计算，不依赖 RT-Thread、不访问 CS1237 总线、不读写 Flash：
*                       - sensor_cal_grid_*    采集 M×N 个标定点 (p, t, u)；
*                       - sensor_cal_fit_auto() 两阶段最小二乘求系数矩阵 C，并做单调性/精度校验；
*                       - sensor_cal_eval()    运行时由原始码 u 和温度 t 反解压力 p；
*                       - sensor_cal_model_is_valid() 判断参数中的模型是否可用。
*
*                     模型（文章式 (4)～(10)，p、t 归一化到 [-1,1]）：
*                       u = Σ_{a=0}^{m-1} Σ_{b=0}^{n-1} c[a][b] · p̂^a · t̂^b
*                       p̂ = (p - p_center) / p_half，t̂ = (t - t_center) / t_half
*                     m=3、n=3 时在线只需解一元二次方程（用牛顿迭代，避免依赖 libm）。
*
*                     N=1 时 n=1，模型退化为“单温度多点标定” u = k0 + k1·p̂ + k2·p̂²，
*                     不需要温度量，可在没有 NTC/PT100 的现有硬件上使用。
*
*                     编译开关（rtconfig.h）：
*                       - DPS_USING_SENSOR_FIT=0  本模块不参与编译，压力换算走三点分段线性；
*                       - DPS_USING_SENSOR_FIT=1  启用本模块；
*                       - DPS_USING_CAL_SELFTEST=1（且 FIT=1）启用合成数据自检。
*
**************************************************************************************************
* @attention
* 数值约定：
*   - 压力 p 单位 0.01 MPa，温度 t 单位 0.1 ℃，原始码 u 为 CS1237 滤波后的 24 位有符号值；
*   - 内部系数与中间量用 float（Cortex-M0+ 无 FPU，走软件浮点）；不调用 sqrtf/fabsf/isfinite；
*   - 压力结果四舍五入到 0.01 MPa；精度指标单位为 0.001 MPa；
*   - 标定时只算一次并保存 C；运行期只做求值，不再做最小二乘。
*
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef SENSOR_CAL_H
#define SENSOR_CAL_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <stdint.h>
#include <stdbool.h>
#include "rtconfig.h"

/*-------------------------------------------defines--------------------------------------------*/
#define SENSOR_CAL_M_MAX                (3U)    /* 压力多项式阶数上限（m=2..3） */
#define SENSOR_CAL_N_MAX                (3U)    /* 温度多项式阶数上限（n=1..3） */
#define SENSOR_CAL_P_POINTS_MAX         (8U)    /* 压力标定点数上限 M */
#define SENSOR_CAL_T_POINTS_MAX         (7U)    /* 温度标定点数上限 N */

#define SENSOR_CAL_MAX_ERROR_PERMILLE   (5)     /* 回代精度阈值：0.5% 量程（千分比） */
#define SENSOR_CAL_MIN_PIVOT            (1.0e-6f) /* 正规方程主元下限 */
#define SENSOR_CAL_MAX_COEF             (1.0e30f) /* 系数合法性上限 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  标定网格：M 个压力点 × N 个温度点，每个交叉点一个原始码
* @note   p[]、t[] 必须严格递增；N=1 时 t_points 可为 NULL。
*         captured[i] 的第 j 位为 1 表示 raw[i][j] 已采集。
*/
typedef struct
{
    uint8_t p_count;                                            /**< 压力点数 M，2~8 */
    uint8_t t_count;                                            /**< 温度点数 N，1~7 */
    int32_t p[SENSOR_CAL_P_POINTS_MAX];                         /**< 压力点，0.01 MPa，递增 */
    int32_t t[SENSOR_CAL_T_POINTS_MAX];                         /**< 温度点，0.1 ℃，递增 */
    int32_t raw[SENSOR_CAL_P_POINTS_MAX][SENSOR_CAL_T_POINTS_MAX]; /**< 原始码 */
    uint8_t captured[SENSOR_CAL_P_POINTS_MAX];                  /**< 每行已采集位图 */
} sensor_cal_grid_t;

/**
* @brief  曲面模型：u = Σ c[a][b] · p̂^a · t̂^b
* @note   m=0 或 n=0 表示无效；拟合成功时 m∈[2,3]、n∈[1,3]。
*         p_center/p_half、t_center/t_half 是标定范围，运行期用于归一化。
*/
typedef struct
{
    uint8_t m;                                                  /**< 压力阶数（系数个数），2~3 */
    uint8_t n;                                                  /**< 温度阶数（系数个数），1~3 */
    int32_t p_center;                                           /**< 压力归一化中心，0.01 MPa */
    int32_t p_half;                                             /**< 压力归一化半宽，0.01 MPa，>0 */
    int32_t t_center;                                           /**< 温度归一化中心，0.1 ℃ */
    int32_t t_half;                                             /**< 温度归一化半宽，0.1 ℃，>0 */
    float   c[SENSOR_CAL_M_MAX][SENSOR_CAL_N_MAX];              /**< 系数 c[a][b] */
} sensor_cal_model_t;

/**
* @brief  返回码
*/
typedef enum
{
    SENSOR_CAL_OK               = 0,
    SENSOR_CAL_ERR_PARAM        = -1,                           /**< 指针/阶数/点数非法 */
    SENSOR_CAL_ERR_DATA         = -2,                           /**< 网格缺失、点不递增 */
    SENSOR_CAL_ERR_SOLVE        = -3,                           /**< 正规方程奇异、系数非法 */
    SENSOR_CAL_ERR_ACCURACY     = -4,                           /**< 单调性或回代精度不达标 */
    SENSOR_CAL_ERR_RANGE        = -5                            /**< 反解无有效根/斜率过小 */
} sensor_cal_status_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  初始化标定网格（清零并拷贝压力/温度点）
* @param  grid     网格
* @param  p_count  压力点数 2~8
* @param  t_count  温度点数 1~7
* @param  p_points 压力点数组，0.01 MPa，严格递增；可为 NULL（先建空网格，随后逐点写入）
* @param  t_points 温度点数组，0.1 ℃，严格递增；可为 NULL（单温度，或随后逐点写入）
* @retval 无
*/
void sensor_cal_grid_reset(sensor_cal_grid_t *grid, uint8_t p_count, uint8_t t_count,
                           const int32_t *p_points, const int32_t *t_points);

/**
* @brief  记录一个标定点的原始码
* @param  grid 网格
* @param  pi   压力点下标
* @param  ti   温度点下标
* @param  raw  原始码
* @retval 无
* @note   下标越界时忽略。
*/
void sensor_cal_grid_capture(sensor_cal_grid_t *grid, uint8_t pi, uint8_t ti, int32_t raw);

/**
* @brief  温度点按降温次序采集时翻转行序，使 t[] 严格递增
* @param  grid 网格
* @retval 无
* @note   sensor_cal_fit() 要求 t[] 严格递增。t[0] 不大于 t[t_count-1]（已是升序）时
*         不做任何事；否则把 t[] 和每一行 raw[i][] 左右翻转。幂等，可重复调用。
*/
void sensor_cal_grid_sort_temperature(sensor_cal_grid_t *grid);

/**
* @brief  按指定阶数做两阶段最小二乘并校验
* @param  grid           标定网格（必须全部采到）
* @param  m              压力阶数 2~3，且 m ≤ p_count
* @param  n              温度阶数 1~3，且 n ≤ t_count
* @param  model          输出：拟合模型（失败时内容不可用）
* @param  max_err_001mpa 输出：全部标定点回代压力的最大误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK / ERR_PARAM / ERR_DATA / ERR_SOLVE / ERR_ACCURACY
* @note   第一阶段逐温度拟合 u(p)，第二阶段逐系数拟合 k_a(t)。
*         校验包括：系数有限、du/dp 同号、回代误差 ≤ 0.5% 量程。
*/
sensor_cal_status_t sensor_cal_fit(const sensor_cal_grid_t *grid, uint8_t m, uint8_t n,
                                   sensor_cal_model_t *model, int32_t *max_err_001mpa);

/**
* @brief  自动选阶拟合：按 (3,3)→(3,2)→(2,3)→(2,2) 从高阶到低阶依次尝试，取第一个达标模型
* @param  grid           标定网格
* @param  model          输出：拟合模型
* @param  max_err_001mpa 输出：最大回代误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK 已找到达标模型
* @retval SENSOR_CAL_ERR_ACCURACY 所有阶次都不达标；model 返回误差最小的一组，调用方不得保存
* @retval 其它错误码
* @note   阶次受点数约束（m ≤ M、n ≤ N），顺序与 sensor_cal_fit_single() 一致：不取“第一个
*         达标的低阶”，理由见该函数说明。全部候选都未通过单调性检查时没有回代误差可比，
*         max_err_001mpa 输出 -1。
*/
sensor_cal_status_t sensor_cal_fit_auto(const sensor_cal_grid_t *grid,
                                        sensor_cal_model_t *model, int32_t *max_err_001mpa);

/**
* @brief  单温度多点拟合：直接由 p[]/raw[] 拟合 u(p)，固定 n=1
* @param  p             压力点数组，0.01 MPa，严格递增
* @param  raw           对应的滤波后原始码
* @param  count         点数 2~SENSOR_CAL_P_POINTS_MAX
* @param  model         输出：拟合模型
* @param  max_err_001mpa 输出：最大回代误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK / ERR_PARAM / ERR_DATA / ERR_SOLVE / ERR_ACCURACY
* @note   不构造完整 M×N 网格（省约 292 B RAM），供 P97 菜单使用。
*         阶次从高到低：count >= 3 时先拟合二次（m=3），满足单调性和 0.5% 量程精度
*         即采用，不满足再退回直线（m=2）。不取“第一个达标的低阶”：最小二乘直线把
*         抛物线残差平分（两端 +NL/2、中点 -NL/2），非线性不超过约 1% 量程的传感器
*         都会停在直线，多点采集换不来精度；
*         失败时返回错误码，model 内容不可用，调用方不得保存。
*/
sensor_cal_status_t sensor_cal_fit_single(const int32_t *p, const int32_t *raw, uint8_t count,
                                          sensor_cal_model_t *model, int32_t *max_err_001mpa);

/**
* @brief  三点数据迁移拟合：经过三点的单调二次曲线；非单调时不生成模型
* @param  p              压力点数组（恰好 3 点），0.01 MPa，严格递增
* @param  raw            对应的原始码
* @param  model          输出：模型（m=3、n=1）
* @param  max_err_001mpa 输出：最大回代误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK / ERR_PARAM / ERR_DATA / ERR_SOLVE / ERR_ACCURACY
* @note   专供“用已存三点标定数据生成曲面模型”的上电迁移：
*         - 二次曲线经过三点，误差为 0，三个标定点的读数与原三点标定一致；
*         - 若二次在标定区间内非单调（两端导数异号，三点曲率/一致性差），返回
*           ERR_ACCURACY 且不生成模型，调用方继续使用三点分段线性。不能退化为直线：
*           直线只能经过其中两点，被舍弃的标定点读数必然偏正，与迁移前的显示不一致；
*         - 不调用 sensor_cal_eval，栈占用只有几十字节；
*         - 失败时 model 被清零（无效），调用方不得保存。
*/
sensor_cal_status_t sensor_cal_fit_three_point(const int32_t *p, const int32_t *raw,
                                               sensor_cal_model_t *model, int32_t *max_err_001mpa);

/**
* @brief  由原始码和温度反解压力
* @param  model       模型（必须有效）
* @param  raw         原始码
* @param  t_01c       温度，0.1 ℃（n=1 时忽略）
* @param  pressure    输出：压力，0.01 MPa
* @param  extrapolated 输出：是否超出标定范围（线性外推）；可为 NULL
* @retval SENSOR_CAL_OK / ERR_PARAM / ERR_RANGE
* @note   |p̂|>1 时不再外推二次曲线，改用端点切线线性外推，与三点标定的外推口径一致。
*         n>1 且温度超出标定范围（|t̂|>1）时，t̂ 限幅到端点：按最近端点温度的曲线换算，
*         不沿温度多项式外推（二次项在范围外容易发散）；此时同样置 extrapolated。
*/
sensor_cal_status_t sensor_cal_eval(const sensor_cal_model_t *model, int32_t raw, int32_t t_01c,
                                    int32_t *pressure, bool *extrapolated);

/**
* @brief  判断模型是否可用（阶数、归一化范围、系数有限性）
* @param  model 模型
* @retval true=可用
*/
bool sensor_cal_model_is_valid(const sensor_cal_model_t *model);

#if defined(DPS_USING_CAL_SELFTEST) && (DPS_USING_CAL_SELFTEST != 0)
/**
* @brief  合成数据自检：已知 C 生成 5×4 网格 → 拟合 → 反解，结果打印到 RTT
* @retval 无
* @note   需要 DPS_USING_SENSOR_FIT=1；不依赖真实传感器和标定数据。
*/
void sensor_cal_selftest(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SENSOR_CAL_H */
