/************************************************************************************************/
/**
* @file               sensor_cal.c
* @author             2088 Project
* @brief              多点标定与温度补偿标定算法实现（两阶段最小二乘 + 曲面反解）。
*
**************************************************************************************************
* @attention
* 算法（文章式 (4)～(10)，本工程只采用其计算方法）：
*   模型：u = Σ_{a=0}^{m-1} Σ_{b=0}^{n-1} c[a][b] · p̂^a · t̂^b
*          p̂ = (p - p_center)/p_half，t̂ = (t - t_center)/t_half
*
*   第一阶段：逐温度点 j 拟合 u(p)，正规方程
*       (Σ p̂^(a+b)) · k[a] = Σ u_ij·p̂^a
*   第二阶段：逐压力系数 a 拟合 k_a(t)，正规方程
*       (Σ t̂^(b+e)) · c[a][b] = Σ k[a][j]·t̂^b
*   两阶段都用部分主元高斯消元；p̂、t̂ ∈ [-1,1] 保证矩阵条件数。
*
*   在线：k_a(t) = Σ c[a][b]·t̂^b，牛顿迭代解 Σ k_a·p̂^a = u；
*         |p̂|>1 时改用端点切线线性外推（不沿二次曲线发散）；
*         |t̂|>1（温度超出标定范围）时 t̂ 限幅到端点，不沿温度多项式外推。
*   选阶：sensor_cal_fit_auto() 与 sensor_cal_fit_single() 都是高阶优先，取第一个达标模型。
*
* 数值：内部 float（软浮点，无 FPU），不使用 sqrtf/fabsf/isfinite 等 libm 函数；
*       高斯消元矩阵最大 3×4，无动态内存。
*       本文件整体受 DPS_USING_SENSOR_FIT 控制，宏为 0 时编译为空。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <string.h>
#include "sensor_cal.h"

#if DPS_USING_SENSOR_FIT

#if defined(DPS_USING_CAL_SELFTEST) && (DPS_USING_CAL_SELFTEST != 0) && \
    defined(DPS_USING_LOG) && (DPS_USING_LOG != 0)
#error "DPS_USING_CAL_SELFTEST=1 requires DPS_USING_LOG=0: 6 KB SRAM cannot hold both."
#endif

#if defined(DPS_USING_CAL_SELFTEST) && (DPS_USING_CAL_SELFTEST != 0)
#include <rtthread.h>
#endif

/*-------------------------------------------defines--------------------------------------------*/
#define SENSOR_CAL_NEWTON_ITER          (8U)        /* 牛顿迭代次数上限 */
#define SENSOR_CAL_NEWTON_EPS           (1.0e-5f)   /* 归一化根的收敛判据 */
#define SENSOR_CAL_MIN_SLOPE_RATIO      (0.01f)     /* 区间内最小斜率/最大斜率 */
#define SENSOR_CAL_NORMALIZED_LIMIT     (1000.0f)   /* 外推后的 p̂ 限幅，防整数溢出 */
#define SENSOR_CAL_ERR_UNKNOWN          (0x7FFFFFFF) /* 没有可比的回代误差（未到回代校验就已失败） */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  浮点绝对值（不依赖 fabsf）
* @param  x 输入
* @retval float |x|
*/
static float cal_abs(float x)
{
    return (x < 0.0f) ? -x : x;
}

/**
* @brief  判断浮点数是否有限（非 NaN/Inf）
* @param  x 输入
* @retval true=有限
* @note   用 IEEE-754 位模式判断，避免引入 libm 的 isfinite。
*/
static bool cal_is_finite(float x)
{
    union
    {
        float    f;
        uint32_t u;
    } v;

    v.f = x;

    return ((v.u & 0x7F800000UL) != 0x7F800000UL);
}

/**
* @brief  多项式求值（Horner）
* @param  coef  系数数组，coef[0] 为常数项
* @param  count 系数个数
* @param  x     自变量
* @retval float 结果
*/
static float cal_poly_eval(const float *coef, uint8_t count, float x)
{
    float y = 0.0f;
    int8_t i;

    for (i = (int8_t)count - 1; i >= 0; i--)
    {
        y = (y * x) + coef[(uint8_t)i];
    }

    return y;
}

/**
* @brief  部分主元高斯消元（原地）
* @param  a 增广矩阵 a[n][n+1]，结果写回 a[i][n]
* @param  n 阶数 1~3
* @retval true=成功，false=奇异/主元过小
*/
static bool cal_solve(float a[SENSOR_CAL_M_MAX][SENSOR_CAL_M_MAX + 1U], uint8_t n)
{
    uint8_t col;
    uint8_t row;
    uint8_t k;

    for (col = 0U; col < n; col++)
    {
        uint8_t pivot = col;
        float max_value = cal_abs(a[col][col]);

        for (row = (uint8_t)(col + 1U); row < n; row++)
        {
            float value = cal_abs(a[row][col]);
            if (value > max_value)
            {
                max_value = value;
                pivot = row;
            }
        }

        if (max_value < SENSOR_CAL_MIN_PIVOT)
        {
            return false;
        }

        if (pivot != col)
        {
            for (k = 0U; k <= n; k++)
            {
                float temp = a[col][k];
                a[col][k] = a[pivot][k];
                a[pivot][k] = temp;
            }
        }

        for (row = 0U; row < n; row++)
        {
            float factor;

            if (row == col)
            {
                continue;
            }

            factor = a[row][col] / a[col][col];
            if (factor != 0.0f)
            {
                for (k = col; k <= n; k++)
                {
                    a[row][k] -= factor * a[col][k];
                }
            }
        }
    }

    for (row = 0U; row < n; row++)
    {
        if (cal_abs(a[row][row]) < SENSOR_CAL_MIN_PIVOT)
        {
            return false;
        }

        a[row][n] /= a[row][row];
        a[row][row] = 1.0f;
    }

    return true;
}

/**
* @brief  第一阶段：逐温度点拟合 u(p) = Σ k[a]·p̂^a
* @param  grid  标定网格
* @param  model 模型（提供 p_center/p_half）
* @param  m     压力阶数
* @param  k     输出：k[a][j]
* @retval true=成功
*/
static bool cal_fit_stage1(const sensor_cal_grid_t *grid, const sensor_cal_model_t *model,
                           uint8_t m, float k[SENSOR_CAL_M_MAX][SENSOR_CAL_T_POINTS_MAX])
{
    uint8_t i;
    uint8_t j;
    uint8_t a;
    uint8_t b;

    for (j = 0U; j < grid->t_count; j++)
    {
        float mat[SENSOR_CAL_M_MAX][SENSOR_CAL_M_MAX + 1U] = { { 0.0f } };

        for (i = 0U; i < grid->p_count; i++)
        {
            float pn = ((float)grid->p[i] - (float)model->p_center) / (float)model->p_half;
            float pw[SENSOR_CAL_M_MAX];

            pw[0] = 1.0f;
            for (a = 1U; a < m; a++)
            {
                pw[a] = pw[a - 1U] * pn;
            }

            for (a = 0U; a < m; a++)
            {
                for (b = 0U; b < m; b++)
                {
                    mat[a][b] += pw[a] * pw[b];
                }
                mat[a][m] += (float)grid->raw[i][j] * pw[a];
            }
        }

        if (!cal_solve(mat, m))
        {
            return false;
        }

        for (a = 0U; a < m; a++)
        {
            k[a][j] = mat[a][m];
        }
    }

    return true;
}

/**
* @brief  第二阶段：逐压力系数拟合 k_a(t) = Σ c[a][b]·t̂^b
* @param  grid  标定网格
* @param  model 模型（提供 t_center/t_half）
* @param  m     压力阶数
* @param  n     温度阶数
* @param  k     第一阶段结果 k[a][j]
* @param  c     输出：系数矩阵
* @retval true=成功
*/
static bool cal_fit_stage2(const sensor_cal_grid_t *grid, const sensor_cal_model_t *model,
                           uint8_t m, uint8_t n,
                           float k[SENSOR_CAL_M_MAX][SENSOR_CAL_T_POINTS_MAX],
                           float c[SENSOR_CAL_M_MAX][SENSOR_CAL_N_MAX])
{
    uint8_t a;
    uint8_t b;
    uint8_t e;
    uint8_t j;

    for (a = 0U; a < m; a++)
    {
        float mat[SENSOR_CAL_N_MAX][SENSOR_CAL_N_MAX + 1U];

        if (n == 1U)
        {
            /* 单温度：k_a 为常数，直接作为 c[a][0] */
            c[a][0] = k[a][0];
            continue;
        }

        memset(mat, 0, sizeof(mat));

        for (j = 0U; j < grid->t_count; j++)
        {
            float tn = ((float)grid->t[j] - (float)model->t_center) / (float)model->t_half;
            float tw[SENSOR_CAL_N_MAX];

            tw[0] = 1.0f;
            for (b = 1U; b < n; b++)
            {
                tw[b] = tw[b - 1U] * tn;
            }

            for (b = 0U; b < n; b++)
            {
                for (e = 0U; e < n; e++)
                {
                    mat[b][e] += tw[b] * tw[e];
                }
                mat[b][n] += k[a][j] * tw[b];
            }
        }

        if (!cal_solve(mat, n))
        {
            return false;
        }

        for (b = 0U; b < n; b++)
        {
            c[a][b] = mat[b][n];
        }
    }

    return true;
}

/**
* @brief  检查拟合曲面在标定范围内的单调性
* @param  model 模型
* @retval true=每个温度下 du/dp̂ 在 [-1,1] 内同号且不接近 0
* @note   t̂ 取 -1/0/1 三个探针；n=1 时三者等价（高次项为 0）。
*/
static bool cal_check_monotonic(const sensor_cal_model_t *model)
{
    static const float t_probe[3] = { -1.0f, 0.0f, 1.0f };
    uint8_t ti;

    for (ti = 0U; ti < 3U; ti++)
    {
        float k[SENSOR_CAL_M_MAX];
        float max_abs = 0.0f;
        float min_abs = SENSOR_CAL_MAX_COEF;
        bool  positive = false;
        bool  negative = false;
        uint8_t a;
        uint8_t i;

        for (a = 0U; a < model->m; a++)
        {
            k[a] = cal_poly_eval(model->c[a], model->n, t_probe[ti]);
        }

        for (i = 0U; i <= 20U; i++)
        {
            float pn = -1.0f + (2.0f * (float)i / 20.0f);
            float slope = k[1];

            if (model->m > 2U)
            {
                slope += 2.0f * k[2] * pn;
            }

            if (slope > 0.0f)
            {
                positive = true;
            }
            else if (slope < 0.0f)
            {
                negative = true;
            }

            if (cal_abs(slope) > max_abs)
            {
                max_abs = cal_abs(slope);
            }
            if (cal_abs(slope) < min_abs)
            {
                min_abs = cal_abs(slope);
            }
        }

        if (positive == negative)                 /* 同为 false（有 0 斜率）或同时出现正负 */
        {
            return false;
        }

        if ((max_abs <= 0.0f) || (min_abs < (max_abs * SENSOR_CAL_MIN_SLOPE_RATIO)))
        {
            return false;
        }
    }

    return true;
}

/**
* @brief  用全部标定点回代压力，检查最大误差
* @param  grid           标定网格
* @param  model          模型
* @param  max_err_001mpa 输出：最大误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK / SENSOR_CAL_ERR_ACCURACY
*/
static sensor_cal_status_t cal_check_accuracy(const sensor_cal_grid_t *grid,
                                              const sensor_cal_model_t *model,
                                              int32_t *max_err_001mpa)
{
    int32_t max_err_01 = 0;
    int32_t limit_001;
    int32_t span_001;
    uint8_t i;
    uint8_t j;

    for (i = 0U; i < grid->p_count; i++)
    {
        for (j = 0U; j < grid->t_count; j++)
        {
            int32_t pressure = 0;
            bool extrapolated = false;
            int32_t err;

            if (sensor_cal_eval(model, grid->raw[i][j], grid->t[j],
                                &pressure, &extrapolated) != SENSOR_CAL_OK)
            {
                return SENSOR_CAL_ERR_ACCURACY;
            }

            err = pressure - grid->p[i];
            if (err < 0)
            {
                err = -err;
            }
            if (err > max_err_01)
            {
                max_err_01 = err;
            }
        }
    }

    if (max_err_001mpa != NULL)
    {
        *max_err_001mpa = max_err_01 * 10;
    }

    /* 量程（0.001 MPa）× 阈值千分比 / 1000 */
    span_001 = (model->p_half * 2) * 10;
    limit_001 = (span_001 * SENSOR_CAL_MAX_ERROR_PERMILLE) / 1000;
    if (limit_001 < 1)
    {
        limit_001 = 1;
    }

    return ((max_err_01 * 10) <= limit_001) ? SENSOR_CAL_OK : SENSOR_CAL_ERR_ACCURACY;
}

/**
* @brief  单温度紧凑数据的回代精度校验
* @param  p              压力点数组
* @param  raw            原始码数组
* @param  count          点数
* @param  model          模型
* @param  max_err_001mpa 输出：最大误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK / SENSOR_CAL_ERR_ACCURACY
*/
static sensor_cal_status_t cal_check_accuracy_single(const int32_t *p, const int32_t *raw,
                                                     uint8_t count, const sensor_cal_model_t *model,
                                                     int32_t *max_err_001mpa)
{
    int32_t max_err_01 = 0;
    int32_t limit_001;
    int32_t span_001;
    uint8_t i;

    for (i = 0U; i < count; i++)
    {
        int32_t pressure = 0;
        bool extrapolated = false;
        int32_t err;

        if (sensor_cal_eval(model, raw[i], 0, &pressure, &extrapolated) != SENSOR_CAL_OK)
        {
            return SENSOR_CAL_ERR_ACCURACY;
        }

        err = pressure - p[i];
        if (err < 0)
        {
            err = -err;
        }
        if (err > max_err_01)
        {
            max_err_01 = err;
        }
    }

    if (max_err_001mpa != NULL)
    {
        *max_err_001mpa = max_err_01 * 10;
    }

    span_001 = (model->p_half * 2) * 10;
    limit_001 = (span_001 * SENSOR_CAL_MAX_ERROR_PERMILLE) / 1000;
    if (limit_001 < 1)
    {
        limit_001 = 1;
    }

    return ((max_err_01 * 10) <= limit_001) ? SENSOR_CAL_OK : SENSOR_CAL_ERR_ACCURACY;
}

/**
* @brief  初始化标定网格
* @param  grid     网格
* @param  p_count  压力点数
* @param  t_count  温度点数
* @param  p_points 压力点数组
* @param  t_points 温度点数组（可为 NULL）
* @retval 无
*/
void sensor_cal_grid_reset(sensor_cal_grid_t *grid, uint8_t p_count, uint8_t t_count,
                           const int32_t *p_points, const int32_t *t_points)
{
    uint8_t i;

    if (grid == NULL)
    {
        return;
    }

    memset(grid, 0, sizeof(sensor_cal_grid_t));

    /* 点数超出上限时保持全零（无效网格），由后续拟合的参数检查拒绝 */
    if ((p_count > SENSOR_CAL_P_POINTS_MAX) || (t_count > SENSOR_CAL_T_POINTS_MAX))
    {
        return;
    }

    grid->p_count = p_count;
    grid->t_count = t_count;

    /* p_points / t_points 可为 NULL：先建空网格，压力/温度点随后逐点写入（标定接口层使用） */
    if (p_points != NULL)
    {
        for (i = 0U; i < p_count; i++)
        {
            grid->p[i] = p_points[i];
        }
    }
    if (t_points != NULL)
    {
        for (i = 0U; i < t_count; i++)
        {
            grid->t[i] = t_points[i];
        }
    }
}

/**
* @brief  记录一个标定点
* @param  grid 网格
* @param  pi   压力点下标
* @param  ti   温度点下标
* @param  raw  原始码
* @retval 无
*/
void sensor_cal_grid_capture(sensor_cal_grid_t *grid, uint8_t pi, uint8_t ti, int32_t raw)
{
    if ((grid == NULL) || (pi >= grid->p_count) || (ti >= grid->t_count) ||
        (pi >= SENSOR_CAL_P_POINTS_MAX) || (ti >= SENSOR_CAL_T_POINTS_MAX))
    {
        return;
    }

    grid->raw[pi][ti] = raw;
    grid->captured[pi] |= (uint8_t)(1U << ti);
}

/**
* @brief  温度点按降温次序采集时翻转行序，使 t[] 严格递增
* @param  grid 网格
* @retval 无
* @note   已是升序时不做任何事；否则 t[] 与每一行 raw[i][] 左右翻转。
*         captured[] 是按温度行的位图，行序翻转后各位含义同步对调，无需改动。
*/
void sensor_cal_grid_sort_temperature(sensor_cal_grid_t *grid)
{
    uint8_t left;
    uint8_t right;
    uint8_t i;

    if ((grid == NULL) || (grid->t_count < 2U) || (grid->t_count > SENSOR_CAL_T_POINTS_MAX) ||
        (grid->p_count > SENSOR_CAL_P_POINTS_MAX))
    {
        return;
    }

    if (grid->t[0] < grid->t[grid->t_count - 1U])
    {
        return;                                     /* 已是升序 */
    }

    for (left = 0U, right = (uint8_t)(grid->t_count - 1U); left < right; )
    {
        int32_t temp = grid->t[left];

        grid->t[left] = grid->t[right];
        grid->t[right] = temp;

        for (i = 0U; i < grid->p_count; i++)
        {
            temp = grid->raw[i][left];
            grid->raw[i][left] = grid->raw[i][right];
            grid->raw[i][right] = temp;
        }

        left++;
        right--;
    }
}

/**
* @brief  判断模型是否可用
* @param  model 模型
* @retval true=可用
*/
bool sensor_cal_model_is_valid(const sensor_cal_model_t *model)
{
    uint8_t a;
    uint8_t b;

    if (model == NULL)
    {
        return false;
    }

    if ((model->m < 2U) || (model->m > SENSOR_CAL_M_MAX))
    {
        return false;
    }
    if ((model->n < 1U) || (model->n > SENSOR_CAL_N_MAX))
    {
        return false;
    }
    if ((model->p_half <= 0) || (model->t_half <= 0))
    {
        return false;
    }

    for (a = 0U; a < model->m; a++)
    {
        for (b = 0U; b < model->n; b++)
        {
            float coef = model->c[a][b];

            if (!cal_is_finite(coef) || (cal_abs(coef) > SENSOR_CAL_MAX_COEF))
            {
                return false;
            }
        }
    }

    return true;
}

/**
* @brief  由原始码和温度反解压力
* @param  model        模型
* @param  raw          原始码
* @param  t_01c        温度，0.1 ℃
* @param  pressure     输出：压力，0.01 MPa
* @param  extrapolated 输出：是否超出标定范围
* @retval SENSOR_CAL_OK / SENSOR_CAL_ERR_PARAM / SENSOR_CAL_ERR_RANGE
*/
sensor_cal_status_t sensor_cal_eval(const sensor_cal_model_t *model, int32_t raw, int32_t t_01c,
                                    int32_t *pressure, bool *extrapolated)
{
    float tn;
    float k[SENSOR_CAL_M_MAX];
    float x;
    float f;
    float df;
    float dx;
    float edge;
    float u_edge;
    float slope;
    float pf;
    bool  converged = false;
    bool  extrap = false;
    uint8_t a;
    uint8_t b;
    uint8_t iter;

    if ((model == NULL) || (pressure == NULL) || !sensor_cal_model_is_valid(model))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    if (extrapolated != NULL)
    {
        *extrapolated = false;
    }

    tn = ((float)(t_01c - model->t_center)) / (float)model->t_half;

    /* 温度超出标定范围：不沿温度多项式外推，t̂ 限幅到端点（按最近端点温度的曲线换算） */
    if (model->n > 1U)
    {
        if (tn < -1.0f)
        {
            tn = -1.0f;
            extrap = true;
        }
        else if (tn > 1.0f)
        {
            tn = 1.0f;
            extrap = true;
        }
    }

    for (a = 0U; a < model->m; a++)
    {
        float tw = 1.0f;

        k[a] = 0.0f;
        for (b = 0U; b < model->n; b++)
        {
            k[a] += model->c[a][b] * tw;
            tw *= tn;
        }
    }

    /* 初值：线性近似；k1 太小时从 0 开始 */
    if (cal_abs(k[1]) > SENSOR_CAL_MIN_PIVOT)
    {
        x = ((float)raw - k[0]) / k[1];
    }
    else
    {
        x = 0.0f;
    }

    for (iter = 0U; iter < SENSOR_CAL_NEWTON_ITER; iter++)
    {
        f = k[0] + (k[1] * x);
        if (model->m > 2U)
        {
            f += k[2] * x * x;
        }
        f -= (float)raw;

        df = k[1];
        if (model->m > 2U)
        {
            df += 2.0f * k[2] * x;
        }

        if (cal_abs(df) < SENSOR_CAL_MIN_PIVOT)
        {
            break;
        }

        dx = f / df;
        x -= dx;

        if (cal_abs(dx) < SENSOR_CAL_NEWTON_EPS)
        {
            converged = true;
            break;
        }

        if ((x < -4.0f) || (x > 4.0f))
        {
            break;
        }
    }

    if (!converged)
    {
        /* 牛顿失败：按 u(0) 的相对位置选端点，用端点切线线性外推 */
        edge = ((float)raw >= k[0]) ? 1.0f : -1.0f;
        extrap = true;
    }
    else if ((x < -1.0f) || (x > 1.0f))
    {
        edge = (x >= 0.0f) ? 1.0f : -1.0f;
        extrap = true;
    }
    else
    {
        edge = 0.0f;                              /* 落在标定范围内，直接使用牛顿根 */
    }

    if (extrap)
    {
        u_edge = k[0] + (k[1] * edge);
        slope = k[1];

        if (model->m > 2U)
        {
            u_edge += k[2] * edge * edge;
            slope += 2.0f * k[2] * edge;
        }

        if (cal_abs(slope) < SENSOR_CAL_MIN_PIVOT)
        {
            return SENSOR_CAL_ERR_RANGE;
        }

        x = edge + (((float)raw - u_edge) / slope);
    }

    if (x < -SENSOR_CAL_NORMALIZED_LIMIT)
    {
        x = -SENSOR_CAL_NORMALIZED_LIMIT;
    }
    if (x > SENSOR_CAL_NORMALIZED_LIMIT)
    {
        x = SENSOR_CAL_NORMALIZED_LIMIT;
    }

    pf = (float)model->p_center + (x * (float)model->p_half);
    if (pf > 2.0e9f)
    {
        pf = 2.0e9f;
    }
    if (pf < -2.0e9f)
    {
        pf = -2.0e9f;
    }

    *pressure = (int32_t)((pf >= 0.0f) ? (pf + 0.5f) : (pf - 0.5f));

    if (extrapolated != NULL)
    {
        *extrapolated = extrap;
    }

    return SENSOR_CAL_OK;
}

/**
* @brief  按指定阶数做两阶段最小二乘并校验
* @param  grid           标定网格
* @param  m              压力阶数
* @param  n              温度阶数
* @param  model          输出模型
* @param  max_err_001mpa 输出最大回代误差
* @retval SENSOR_CAL_OK / 错误码
*/
sensor_cal_status_t sensor_cal_fit(const sensor_cal_grid_t *grid, uint8_t m, uint8_t n,
                                   sensor_cal_model_t *model, int32_t *max_err_001mpa)
{
    float k[SENSOR_CAL_M_MAX][SENSOR_CAL_T_POINTS_MAX];
    int32_t span;
    uint8_t i;
    uint8_t j;

    if ((grid == NULL) || (model == NULL))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    if ((grid->p_count < 2U) || (grid->p_count > SENSOR_CAL_P_POINTS_MAX) ||
        (grid->t_count < 1U) || (grid->t_count > SENSOR_CAL_T_POINTS_MAX))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    if ((m < 2U) || (m > SENSOR_CAL_M_MAX) || (m > grid->p_count) ||
        (n < 1U) || (n > SENSOR_CAL_N_MAX) || (n > grid->t_count))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    if ((grid->t_count == 1U) && (n != 1U))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    for (i = 0U; i < grid->p_count; i++)
    {
        if ((i > 0U) && (grid->p[i] <= grid->p[i - 1U]))
        {
            return SENSOR_CAL_ERR_DATA;
        }

        for (j = 0U; j < grid->t_count; j++)
        {
            if ((grid->captured[i] & (uint8_t)(1U << j)) == 0U)
            {
                return SENSOR_CAL_ERR_DATA;
            }
        }
    }

    for (j = 1U; j < grid->t_count; j++)
    {
        if (grid->t[j] <= grid->t[j - 1U])
        {
            return SENSOR_CAL_ERR_DATA;
        }
    }

    memset(model, 0, sizeof(sensor_cal_model_t));
    model->m = m;
    model->n = n;

    /* 归一化范围：半宽取 (span+1)/2，保证两端点映射到 [-1,1] 内 */
    span = grid->p[grid->p_count - 1U] - grid->p[0];
    model->p_center = grid->p[0] + (span / 2);
    model->p_half = (span + 1) / 2;
    if (model->p_half <= 0)
    {
        return SENSOR_CAL_ERR_DATA;
    }

    if ((grid->t_count == 1U) || (n == 1U))
    {
        model->t_center = grid->t[0];
        model->t_half = 1;
    }
    else
    {
        span = grid->t[grid->t_count - 1U] - grid->t[0];
        model->t_center = grid->t[0] + (span / 2);
        model->t_half = (span + 1) / 2;
        if (model->t_half <= 0)
        {
            return SENSOR_CAL_ERR_DATA;
        }
    }

    if (!cal_fit_stage1(grid, model, m, k))
    {
        return SENSOR_CAL_ERR_SOLVE;
    }

    if (!cal_fit_stage2(grid, model, m, n, k, model->c))
    {
        return SENSOR_CAL_ERR_SOLVE;
    }

    if (!sensor_cal_model_is_valid(model))
    {
        return SENSOR_CAL_ERR_SOLVE;
    }

    if (!cal_check_monotonic(model))
    {
        /* 未做回代校验：显式给出“没有可比误差”，调用方才不会把本候选当成误差 0 的最优解 */
        if (max_err_001mpa != NULL)
        {
            *max_err_001mpa = SENSOR_CAL_ERR_UNKNOWN;
        }
        return SENSOR_CAL_ERR_ACCURACY;
    }

    return cal_check_accuracy(grid, model, max_err_001mpa);
}

/**
* @brief  自动选阶拟合：高阶优先
* @param  grid           标定网格
* @param  model          输出模型
* @param  max_err_001mpa 输出最大回代误差
* @retval SENSOR_CAL_OK / 错误码
* @note   按 (3,3)→(3,2)→(2,3)→(2,2) 从高阶到低阶尝试（受点数约束），取第一个达标模型，
*         与 sensor_cal_fit_single() 的选阶规则一致。文章的升阶顺序是先取第一个达标的
*         低阶，但低阶模型能通过 0.5% 量程校验的同时，残差在显示上仍看得出来。
*         误差最小的候选直接写进调用方的 model，不在栈上再放一份 60 B 的模型。
*/
sensor_cal_status_t sensor_cal_fit_auto(const sensor_cal_grid_t *grid,
                                        sensor_cal_model_t *model, int32_t *max_err_001mpa)
{
    int32_t best_err = SENSOR_CAL_ERR_UNKNOWN;
    sensor_cal_status_t best_status = SENSOR_CAL_ERR_DATA;
    bool have_best = false;
    uint8_t max_m;
    uint8_t max_n;
    uint8_t n_min;
    uint8_t m;
    uint8_t n;

    if ((grid == NULL) || (model == NULL))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    if ((grid->p_count < 2U) || (grid->t_count < 1U))
    {
        return SENSOR_CAL_ERR_DATA;
    }

    max_m = (grid->p_count < SENSOR_CAL_M_MAX) ? grid->p_count : SENSOR_CAL_M_MAX;
    max_n = (grid->t_count < SENSOR_CAL_N_MAX) ? grid->t_count : SENSOR_CAL_N_MAX;

    if (max_m < 2U)
    {
        return SENSOR_CAL_ERR_DATA;
    }

    /* 有 2 个以上温度点时不考虑 n=1：单温度曲线只用得上第 1 个温度行的数据 */
    n_min = (max_n >= 2U) ? 2U : 1U;

    /* 从高阶到低阶：n、m 减到下界以下循环即结束，uint8_t 不会下溢 */
    for (n = max_n; n >= n_min; n--)
    {
        for (m = max_m; m >= 2U; m--)
        {
            sensor_cal_model_t candidate;
            int32_t err = 0;
            sensor_cal_status_t status;

            status = sensor_cal_fit(grid, m, n, &candidate, &err);

            if (status == SENSOR_CAL_OK)
            {
                *model = candidate;
                if (max_err_001mpa != NULL)
                {
                    *max_err_001mpa = err;
                }
                return SENSOR_CAL_OK;
            }

            if (status == SENSOR_CAL_ERR_ACCURACY)
            {
                if (!have_best || (err < best_err))
                {
                    *model = candidate;              /* 目前误差最小的候选，直接放进输出缓冲 */
                    best_err = err;
                    best_status = status;
                    have_best = true;
                }
            }
            else if (!have_best)
            {
                best_status = status;
            }
        }
    }

    if (have_best && (max_err_001mpa != NULL))
    {
        /* 全部候选都没通过单调性检查时没有可比的回代误差 */
        *max_err_001mpa = (best_err == SENSOR_CAL_ERR_UNKNOWN) ? -1 : best_err;
    }

    return best_status;
}

/**
* @brief  单温度多点拟合：直接由 p[]/raw[] 拟合 u(p)，固定 n=1
* @param  p             压力点数组，0.01 MPa，严格递增
* @param  raw           对应的滤波后原始码
* @param  count         点数 2~SENSOR_CAL_P_POINTS_MAX
* @param  model         输出模型
* @param  max_err_001mpa 输出最大回代误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK / 错误码
* @note   不构造完整 M×N 网格，供 P97 菜单使用。
*         阶次从高到低：count >= 3 时先拟合二次（m=3），通过单调性和精度校验即采用，
*         不通过再退回直线（m=2）。不取“第一个达标的低阶”：最小二乘直线把抛物线
*         残差平分（两端 +NL/2、中点 -NL/2），非线性不超过约 1% 量程的传感器都会
*         停在直线，多点采集换不来精度。通过/失败的判定与阶次顺序无关，只是优先取
*         更精确的那一组。
*         失败时返回错误码，model 内容不可用，调用方不得保存。
*/
sensor_cal_status_t sensor_cal_fit_single(const int32_t *p, const int32_t *raw, uint8_t count,
                                          sensor_cal_model_t *model, int32_t *max_err_001mpa)
{
    int32_t best_err = 0x7FFFFFFF;
    sensor_cal_status_t best_status = SENSOR_CAL_ERR_DATA;
    int32_t span;
    uint8_t max_m;
    uint8_t m;
    uint8_t i;

    if ((p == NULL) || (raw == NULL) || (model == NULL))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    if ((count < 2U) || (count > SENSOR_CAL_P_POINTS_MAX))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    for (i = 1U; i < count; i++)
    {
        if (p[i] <= p[i - 1U])
        {
            return SENSOR_CAL_ERR_DATA;
        }
    }

    span = p[count - 1U] - p[0];
    if (span <= 0)
    {
        return SENSOR_CAL_ERR_DATA;
    }

    max_m = (count < SENSOR_CAL_M_MAX) ? count : SENSOR_CAL_M_MAX;

    /* 阶次从高到低（见函数说明）；m 减到 1 时条件不成立，不会下溢 */
    for (m = max_m; m >= 2U; m--)
    {
        float mat[SENSOR_CAL_M_MAX][SENSOR_CAL_M_MAX + 1U] = { { 0.0f } };
        sensor_cal_status_t status;
        int32_t err = 0;
        uint8_t a;
        uint8_t b;

        /* 直接使用输出模型作为候选，避免在栈上再放一份 60 B 的模型 */
        memset(model, 0, sizeof(sensor_cal_model_t));
        model->m = m;
        model->n = 1U;
        model->p_center = p[0] + (span / 2);
        model->p_half = (span + 1) / 2;
        model->t_center = 0;
        model->t_half = 1;

        for (i = 0U; i < count; i++)
        {
            float pn = ((float)p[i] - (float)model->p_center) / (float)model->p_half;
            float pw[SENSOR_CAL_M_MAX];

            pw[0] = 1.0f;
            for (a = 1U; a < m; a++)
            {
                pw[a] = pw[a - 1U] * pn;
            }

            for (a = 0U; a < m; a++)
            {
                for (b = 0U; b < m; b++)
                {
                    mat[a][b] += pw[a] * pw[b];
                }
                mat[a][m] += (float)raw[i] * pw[a];
            }
        }

        if (!cal_solve(mat, m))
        {
            best_status = SENSOR_CAL_ERR_SOLVE;
            continue;
        }

        for (a = 0U; a < m; a++)
        {
            model->c[a][0] = mat[a][m];
        }

        if (!sensor_cal_model_is_valid(model))
        {
            best_status = SENSOR_CAL_ERR_SOLVE;
            continue;
        }

        if (!cal_check_monotonic(model))
        {
            best_status = SENSOR_CAL_ERR_ACCURACY;
            continue;
        }

        status = cal_check_accuracy_single(p, raw, count, model, &err);

        if (status == SENSOR_CAL_OK)
        {
            if (max_err_001mpa != NULL)
            {
                *max_err_001mpa = err;
            }
            return SENSOR_CAL_OK;
        }

        if (err < best_err)
        {
            best_err = err;
        }
        best_status = status;
    }

    if (max_err_001mpa != NULL)
    {
        *max_err_001mpa = (best_err == 0x7FFFFFFF) ? 0 : best_err;
    }

    return best_status;
}

/**
* @brief  三点数据迁移拟合：经过三点的单调二次曲线；非单调时不生成模型
* @param  p              压力点数组（恰好 3 点），0.01 MPa，严格递增
* @param  raw            对应的原始码
* @param  model          输出：模型（m=3、n=1）
* @param  max_err_001mpa 输出：最大回代误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK / ERR_PARAM / ERR_DATA / ERR_SOLVE / ERR_ACCURACY
* @note   专供“用已存三点标定数据生成曲面模型”的上电迁移：
*         - 二次曲线经过三点，回代误差为 0，三个标定点的读数与原三点标定一致；
*         - 若二次在标定区间内非单调（两端导数异号，三点曲率/一致性差），返回
*           ERR_ACCURACY 且不生成模型，调用方继续使用三点分段线性。不能退化为直线：
*           直线只能经过其中两点，被舍弃的标定点读数必然偏正，与迁移前的显示不一致；
*         - 本函数不调用 sensor_cal_eval/牛顿迭代，栈占用只有几十字节；
*         - 失败时 model 被清零（无效），调用方不得保存。
*/
sensor_cal_status_t sensor_cal_fit_three_point(const int32_t *p, const int32_t *raw,
                                               sensor_cal_model_t *model, int32_t *max_err_001mpa)
{
    float pn[3];
    float u[3];
    float d01;
    float d12;
    float c0;
    float c1;
    float c2;
    float d0;
    float d2;
    int32_t span;
    uint8_t i;

    if ((p == NULL) || (raw == NULL) || (model == NULL))
    {
        return SENSOR_CAL_ERR_PARAM;
    }

    /* 先清零：任何失败路径下 model 都保持无效（m=0），不会被当成可用模型 */
    memset(model, 0, sizeof(sensor_cal_model_t));

    if ((p[0] >= p[1]) || (p[1] >= p[2]))
    {
        return SENSOR_CAL_ERR_DATA;
    }

    span = p[2] - p[0];
    if (span <= 0)
    {
        return SENSOR_CAL_ERR_DATA;
    }
    model->n = 1U;
    model->p_center = p[0] + (span / 2);
    model->p_half = (span + 1) / 2;
    model->t_center = 0;
    model->t_half = 1;

    for (i = 0U; i < 3U; i++)
    {
        pn[i] = ((float)p[i] - (float)model->p_center) / (float)model->p_half;
        u[i] = (float)raw[i];
    }

    /* 二次曲线：经过三点的精确解（均差形式） */
    d01 = (u[1] - u[0]) / (pn[1] - pn[0]);
    d12 = (u[2] - u[1]) / (pn[2] - pn[1]);
    c2 = (d12 - d01) / (pn[2] - pn[0]);
    c1 = d01 - (c2 * (pn[1] + pn[0]));
    c0 = u[0] - (c1 * pn[0]) - (c2 * pn[0] * pn[0]);

    /* 导数是 p̂ 的一次函数：两端同号即在整个标定区间内单调可逆 */
    d0 = c1 + (2.0f * c2 * pn[0]);
    d2 = c1 + (2.0f * c2 * pn[2]);

    if (!(((d0 > 0.0f) && (d2 > 0.0f)) || ((d0 < 0.0f) && (d2 < 0.0f))))
    {
        /* 非单调：不生成模型，调用方继续用三点分段线性。
         * 不能改用直线或其它不经过三点的曲线：被舍弃的标定点读数必然偏正，
         * 而三点数据与 P98 零点是配套标定的，保留零点也抵消不了这个偏移。 */
        return SENSOR_CAL_ERR_ACCURACY;
    }

    model->m = 3U;
    model->c[0][0] = c0;
    model->c[1][0] = c1;
    model->c[2][0] = c2;

    if (!sensor_cal_model_is_valid(model))
    {
        model->m = 0U;
        return SENSOR_CAL_ERR_SOLVE;
    }

    /* 曲线经过三点，回代误差为 0 */
    if (max_err_001mpa != NULL)
    {
        *max_err_001mpa = 0;
    }

    return SENSOR_CAL_OK;
}

#if defined(DPS_USING_CAL_SELFTEST) && (DPS_USING_CAL_SELFTEST != 0)
/*----------------------------------------自检（合成数据）-------------------------------------*/
/**
* @brief  自检用的已知系数矩阵（归一化坐标）
* @note   高次项取足够大，使 (2,2)/(3,2)/(2,3) 都达不到 0.5% 量程阈值，从而能验证 (3,3)。
*/
static const float s_selftest_c[SENSOR_CAL_M_MAX][SENSOR_CAL_N_MAX] =
{
    { 12000.0f,  400.0f,  800.0f },
    {  9000.0f, -250.0f,   40.0f },
    {  1500.0f,  120.0f, -300.0f },
};

/**
* @brief  自检用的合成原始码：已知系数矩阵在 (p̂, t̂) 处的值，四舍五入为整数
* @param  pn 归一化压力
* @param  tn 归一化温度
* @retval int32_t 原始码
*/
static int32_t cal_selftest_sample(float pn, float tn)
{
    float pw[SENSOR_CAL_M_MAX];
    float tw[SENSOR_CAL_N_MAX];
    float u = 0.0f;
    uint8_t a;
    uint8_t b;

    pw[0] = 1.0f;
    tw[0] = 1.0f;
    for (a = 1U; a < SENSOR_CAL_M_MAX; a++)
    {
        pw[a] = pw[a - 1U] * pn;
    }
    for (b = 1U; b < SENSOR_CAL_N_MAX; b++)
    {
        tw[b] = tw[b - 1U] * tn;
    }

    for (a = 0U; a < SENSOR_CAL_M_MAX; a++)
    {
        for (b = 0U; b < SENSOR_CAL_N_MAX; b++)
        {
            u += s_selftest_c[a][b] * pw[a] * tw[b];
        }
    }

    return (int32_t)((u >= 0.0f) ? (u + 0.5f) : (u - 0.5f));
}

/**
* @brief  合成数据自检：已知 C 生成 5×4 网格 → 拟合 → 反解，结果打印到 RTT
* @retval 无
* @note   另有两个用例：单温度 5 点（sensor_cal_fit_single），以及降序采集的 5×3 温度网格
*         （sensor_cal_grid_sort_temperature + 高阶优先的 sensor_cal_fit_auto）。
*/
void sensor_cal_selftest(void)
{
    static const int32_t p_points[5] = { 0, 2500, 5000, 7500, 10000 };
    static const int32_t t_points[4] = { -400, 0, 400, 800 };
    static const int32_t desc_t[3] = { 800, 200, -400 };
    static sensor_cal_grid_t grid;
    static sensor_cal_model_t temp_model;               /* 降序温度网格的拟合结果 */
    sensor_cal_model_t model;
    sensor_cal_model_t auto_model;
    sensor_cal_model_t single_model;
    sensor_cal_status_t status;
    sensor_cal_status_t auto_status;
    sensor_cal_status_t temp_status;
    int32_t err = -1;
    int32_t auto_err = -1;
    int32_t single_err = -1;
    int32_t temp_err = -1;
    int32_t desc_raw;
    int32_t single_raw[5];
    rt_tick_t bench_start;
    uint32_t bench_fit_ms;
    uint32_t bench_auto_ms;
    bool pass = true;
    bool single_pass = true;
    bool temp_pass = true;
    uint8_t i;
    uint8_t j;

    memset(&auto_model, 0, sizeof(auto_model));
    sensor_cal_grid_reset(&grid, 5U, 4U, p_points, t_points);

    for (i = 0U; i < 5U; i++)
    {
        for (j = 0U; j < 4U; j++)
        {
            sensor_cal_grid_capture(&grid, i, j,
                                    cal_selftest_sample(((float)p_points[i] - 5000.0f) / 5000.0f,
                                                        ((float)t_points[j] - 200.0f) / 600.0f));
        }
    }

    status = sensor_cal_fit(&grid, 3U, 3U, &model, &err);
    if ((status != SENSOR_CAL_OK) || (err > 1))
    {
        pass = false;
    }
    else
    {
        for (i = 0U; (i < 5U) && pass; i++)
        {
            for (j = 0U; (j < 4U) && pass; j++)
            {
                int32_t pressure = 0;
                bool extrapolated = false;

                status = sensor_cal_eval(&model, grid.raw[i][j], t_points[j],
                                         &pressure, &extrapolated);
                if ((status != SENSOR_CAL_OK) || (pressure < (p_points[i] - 1)) ||
                    (pressure > (p_points[i] + 1)))
                {
                    pass = false;
                }
            }
        }
    }

    /* 单温度 5 点：同一 C 在 t=200（t̂=0）处的截面 */
    for (i = 0U; i < 5U; i++)
    {
        single_raw[i] = cal_selftest_sample(((float)p_points[i] - 5000.0f) / 5000.0f, 0.0f);
    }

    status = sensor_cal_fit_single(p_points, single_raw, 5U, &single_model, &single_err);
    if ((status != SENSOR_CAL_OK) || (single_err > 1))
    {
        single_pass = false;
    }
    else
    {
        for (i = 0U; (i < 5U) && single_pass; i++)
        {
            int32_t pressure = 0;
            bool extrapolated = false;

            status = sensor_cal_eval(&single_model, single_raw[i], 0, &pressure, &extrapolated);
            if ((status != SENSOR_CAL_OK) || (pressure < (p_points[i] - 1)) ||
                (pressure > (p_points[i] + 1)))
            {
                single_pass = false;
            }
        }
    }

    if (!single_pass)
    {
        pass = false;
    }

    /* 基准：3×3 拟合（含单调性/回代校验）重复 5 次，rt_tick 分辨率 1 ms */
    bench_start = rt_tick_get();
    for (i = 0U; i < 5U; i++)
    {
        (void)sensor_cal_fit(&grid, 3U, 3U, &model, &err);
    }
    bench_fit_ms = (uint32_t)(rt_tick_get() - bench_start);

    bench_start = rt_tick_get();
    auto_status = sensor_cal_fit_auto(&grid, &auto_model, &auto_err);
    bench_auto_ms = (uint32_t)(rt_tick_get() - bench_start);

    if (auto_status != SENSOR_CAL_OK)
    {
        pass = false;
    }

    /* 降序温度网格：同一组 C 在 t̂ = 1 / 0 / -1（80 / 20 / -40 ℃）处的截面，按 80→20→-40
     * 存入；翻转行序后自动选阶拟合（3 个温度点、n=3 应精确通过），再逐点反解 */
    sensor_cal_grid_reset(&grid, 5U, 3U, p_points, desc_t);
    for (i = 0U; i < 5U; i++)
    {
        for (j = 0U; j < 3U; j++)
        {
            sensor_cal_grid_capture(&grid, i, j,
                                    cal_selftest_sample(((float)p_points[i] - 5000.0f) / 5000.0f,
                                                        (float)(1 - (int32_t)j)));
        }
    }

    desc_raw = grid.raw[4][0];                      /* 100 MPa、80 ℃ 的原始码，翻转后应落到 t[2] */
    sensor_cal_grid_sort_temperature(&grid);

    temp_pass = (grid.t[0] == -400) && (grid.t[1] == 200) && (grid.t[2] == 800) &&
                (grid.raw[4][2] == desc_raw) &&
                (grid.raw[4][0] == cal_selftest_sample(1.0f, -1.0f));

    temp_status = sensor_cal_fit_auto(&grid, &temp_model, &temp_err);
    if ((temp_status != SENSOR_CAL_OK) || (temp_err > 1) ||
        (temp_model.m != 3U) || (temp_model.n != 3U))
    {
        temp_pass = false;
    }

    for (i = 0U; (i < 5U) && temp_pass; i++)
    {
        for (j = 0U; (j < 3U) && temp_pass; j++)
        {
            int32_t pressure = 0;
            bool extrapolated = true;

            if ((sensor_cal_eval(&temp_model, grid.raw[i][j], grid.t[j],
                                 &pressure, &extrapolated) != SENSOR_CAL_OK) ||
                extrapolated ||
                (pressure < (p_points[i] - 1)) || (pressure > (p_points[i] + 1)))
            {
                temp_pass = false;
            }
        }
    }

    if (!temp_pass)
    {
        pass = false;
    }

    rt_kprintf("cal selftest: %s fit33_err=%d auto=%u/%u err=%d\r\n",
               pass ? "PASS" : "FAIL",
               (int)err,
               (unsigned int)auto_model.m,
               (unsigned int)auto_model.n,
               (int)auto_err);
    rt_kprintf("cal single: %s err=%d\r\n",
               single_pass ? "PASS" : "FAIL", (int)single_err);
    rt_kprintf("cal temp grid: %s m=%u n=%u err=%d\r\n",
               temp_pass ? "PASS" : "FAIL",
               (unsigned int)temp_model.m, (unsigned int)temp_model.n, (int)temp_err);
    rt_kprintf("cal bench: fit33 x5=%u ms, auto=%u ms\r\n",
               (unsigned int)bench_fit_ms, (unsigned int)bench_auto_ms);
}
#endif /* DPS_USING_CAL_SELFTEST */

#endif /* DPS_USING_SENSOR_FIT */
