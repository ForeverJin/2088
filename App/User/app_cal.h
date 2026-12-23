/************************************************************************************************/
/**
* @file               app_cal.h
* @author             2088 Project
* @brief              标定接口层：会话管理、录入校验、稳定采集、拟合与提交。
*
*                     把“什么数据算合格、怎么拟合、怎么落盘”集中在本模块，前端只负责取数和交互：
*                       - 按键菜单（app_menu.c 的 P96）是第一个前端；
*                       - 485 上位机标定（app_modbus.c 的标定寄存器）是第二个前端，调用同一组接口。
*
*                     模型是 M 个压力点 × N 个温度点的网格（N=1 即单温度多点标定）：
*                       app_cal_begin()             开启会话（同一时间只有一个前端能标定）
*                       app_cal_set_pressure()      写入压力点（内部 kPa）
*                       app_cal_set_temperature()   写入温度点（0.1 ℃）
*                       app_cal_capture()           写入原始码
*                       app_cal_fit()               拟合，不改参数
*                       app_cal_commit()            写模型 + 清零点 + 事务提交落盘
*                       app_cal_abort()             放弃
*
*                     数据可以由前端显式给出（上位机写入），也可以由设备自己采：
*                       - 显式录入：app_cal_set_temperature() / app_cal_capture()，立即返回校验结果；
*                       - 设备自采：app_cal_temp_capture_start/poll()、app_cal_point_capture_start/poll()，
*                         非阻塞步进，前端在自己的周期循环里调用 poll()，返回 APP_CAL_BUSY 表示还在等；
*                       - 只取一个稳定值、不入网格：app_cal_acquire_start/poll()
*                         （阻塞封装 app_cal_acquire_wait()）。
*
*                     调用示例（按键前端 P96，菜单线程 10 ms 循环）：
*                       app_cal_begin(APP_CAL_OWNER_MENU, m, n);
*                       选到第 ti 个温度点、按下 SET：app_cal_temp_capture_start(APP_CAL_OWNER_MENU, ti);
*                       循环里：st = app_cal_temp_capture_poll();      st == APP_CAL_BUSY 继续等
*                       第 ti 行第 pi 个压力点、按下 SET：app_cal_point_capture_start(APP_CAL_OWNER_MENU, pi, ti);
*                       循环里：st = app_cal_point_capture_poll();
*                       全部采满：app_cal_fit(&model, &err) == SENSOR_CAL_OK → app_cal_commit(APP_CAL_OWNER_MENU, &model)
*                       任何时候放弃：app_cal_abort(APP_CAL_OWNER_MENU)
*
*                     调用示例（485 前端 app_modbus.c，上位机显式给数据）：
*                       app_cal_begin(APP_CAL_OWNER_HOST, m, n);
*                       app_cal_set_pressure(APP_CAL_OWNER_HOST, i, p[i]);
*                       app_cal_set_temperature(APP_CAL_OWNER_HOST, j, t[j]);
*                       app_cal_capture(APP_CAL_OWNER_HOST, i, j, raw);
*                       app_cal_fit(&model, &err);  读回模型后 app_cal_commit(APP_CAL_OWNER_HOST, &model)
*
**************************************************************************************************
* @attention
* 约定：
*   1. 本模块不建线程、不处理按键、不打印日志；除 app_cal_acquire_wait() 外都不阻塞，可以在
*      任意线程调用。app_cal_fit()（25~100 ms）和 app_cal_commit()（Flash 写 3~5 ms）必须在
*      线程上下文里调用，不能在中断里调用。
*   2. 会话由开启它的前端独占（owner）：其它前端调用录入/收尾函数返回 APP_CAL_ERR_STATE。
*      新前端接入时在 app_cal_owner_t 里加一个自己的枚举值。
*   3. 校验不通过时不录入，返回 APP_CAL_ERR_DATA，原因用 app_cal_last_fail() 读取；已录入的
*      数据不受影响，前端可以改数据重试或放弃。
*   4. 采集步进是单实例：同一时间只能有一个采集在进行，再启动返回 APP_CAL_ERR_BUSY。
*   5. 参数落盘由 param.c 内部互斥量与事务提交串行化（菜单线程与 485 线程都会写参数），
*      调用方不需要再加锁。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/* 避免头文件重复引用 */
#ifndef APP_CAL_H
#define APP_CAL_H

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "sensor.h"

/*-------------------------------------------defines--------------------------------------------*/
#define APP_CAL_M_MIN                   (3U)    /* 压力点数下限 */
#define APP_CAL_M_MAX                   (SENSOR_CAL_P_POINTS_MAX) /* 压力点数上限 8 */
#define APP_CAL_N_MAX                   (SENSOR_CAL_T_POINTS_MAX) /* 温度点数上限 7；N=1 即单温度多点标定 */

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  标定前端（会话所有者）
*/
typedef enum
{
    APP_CAL_OWNER_NONE = 0,                           /**< 无（无效值） */
    APP_CAL_OWNER_MENU,                               /**< 按键菜单（P96） */
    APP_CAL_OWNER_HOST                                /**< 上位机（485 等通信接口，预留） */
} app_cal_owner_t;

/**
* @brief  稳定采集的数据源
*/
typedef enum
{
    APP_CAL_SRC_RAW = 0,                              /**< JHM1400F 驱动读数 */
    APP_CAL_SRC_TEMP                                  /**< GX1832 温度，0.1 ℃ */
} app_cal_source_t;

/**
* @brief  返回码
*/
typedef enum
{
    APP_CAL_OK               = 0,
    APP_CAL_BUSY             = 1,                     /**< 采集步进：等待中，继续 poll */
    APP_CAL_ERR_PARAM        = -1,                    /**< 指针为空、下标或参数越界 */
    APP_CAL_ERR_STATE        = -2,                    /**< 没有会话、不是会话所有者，或当前不允许该操作 */
    APP_CAL_ERR_BUSY         = -3,                    /**< 已有标定会话，或采集步进正在进行 */
    APP_CAL_ERR_DATA         = -4,                    /**< 校验不通过，原因见 app_cal_last_fail() */
    APP_CAL_ERR_TIMEOUT      = -5                     /**< 采集等待超时 */
} app_cal_status_t;

/**
* @brief  APP_CAL_ERR_DATA 的详细原因
*/
typedef enum
{
    APP_CAL_FAIL_NONE = 0,                            /**< 没有失败 */
    APP_CAL_FAIL_PRESSURE_UNSET,                      /**< 本行已录入的压力点还没有设定压力值 */
    APP_CAL_FAIL_PRESSURE_ORDER,                      /**< 已录入的相邻压力点没有严格递增 */
    APP_CAL_FAIL_TEMP_ORDER,                          /**< 温度点差值方向与前两个点不一致 */
    APP_CAL_FAIL_TEMP_STEP,                           /**< 与前一个温度点的间距不足 5.0 ℃ */
    APP_CAL_FAIL_RAW_DIRECTION,                       /**< 同一温度行内相邻原始码方向不一致 */
    APP_CAL_FAIL_RAW_SPAN,                            /**< 同一温度行内相邻原始码跨度不足 SENSOR_CAL_MIN_SPAN */
    APP_CAL_FAIL_SOURCE,                              /**< 采样源无效（温度失效） */
    APP_CAL_FAIL_INCOMPLETE                           /**< 网格没有录满就请求拟合 */
} app_cal_fail_t;

/**
* @brief  会话概况（任何前端都可读）
*/
typedef struct
{
    bool    active;                                   /**< 是否有标定会话 */
    bool    complete;                                 /**< 网格是否已全部录满 */
    uint8_t m;                                        /**< 压力点数 */
    uint8_t n;                                        /**< 温度点数 */
    uint8_t captured;                                 /**< 已录入的格点数 */
} app_cal_info_t;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  开启一次标定会话
* @param  owner 发起的前端
* @param  m     压力点数 APP_CAL_M_MIN~APP_CAL_M_MAX
* @param  n     温度点数 1~APP_CAL_N_MAX；1 即单温度多点标定
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_BUSY（已有会话或菜单 AdL~AdH/P97 标定占用）
* @note   同一时间只有一个前端能标定。新会话从空网格开始，压力点、温度点、原始码逐个录入。
*         结束会话只有两条路径：app_cal_commit() 或 app_cal_abort()。
*/
app_cal_status_t app_cal_begin(app_cal_owner_t owner, uint8_t m, uint8_t n);

/**
* @brief  放弃本次标定，丢弃网格并结束会话
* @param  owner 发起的前端
* @retval APP_CAL_OK / APP_CAL_ERR_STATE（会话属于别的前端）
* @note   没有会话时也返回 APP_CAL_OK。由本会话的步进采集启动的等待一并停止。
*/
app_cal_status_t app_cal_abort(app_cal_owner_t owner);

/**
* @brief  取会话概况
* @param  info 输出
* @retval 无
*/
void app_cal_get_info(app_cal_info_t *info);

/**
* @brief  只读回读标定网格
* @retval 网格指针；没有会话时返回 RT_NULL
* @note   指针在会话结束后失效。app_cal_fit() 之后温度行为升序。
*/
const sensor_cal_grid_t *app_cal_grid(void);

/**
* @brief  设定一个压力点
* @param  owner    发起的前端
* @param  pi       压力点下标
* @param  pressure 压力，kPa，0~SENSOR_PRESSURE_MAX
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE
* @note   只记录数值，递增关系在录入原始码和拟合时校验。内部统一 kPa；
*         485 寄存器与标定页的 0.01 MPa 由前端在边界换算。
*/
app_cal_status_t app_cal_set_pressure(app_cal_owner_t owner, uint8_t pi, int32_t pressure);

/**
* @brief  录入一个温度点（由前端给出温度）
* @param  owner 发起的前端
* @param  ti    温度点下标
* @param  t_01c 温度，0.1 ℃
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE / APP_CAL_ERR_DATA
* @note   温度点按下标递增录入（ti 必须是下一个未录入的下标），不能跳过或改写。
*         升温、降温采集都接受：与上一个温度点的间距 ≥ 5.0 ℃；从第 3 个点起差值方向
*         必须与第 1、2 个点相同，否则 APP_CAL_FAIL_TEMP_STEP / APP_CAL_FAIL_TEMP_ORDER。
*/
app_cal_status_t app_cal_set_temperature(app_cal_owner_t owner, uint8_t ti, int32_t t_01c);

/**
* @brief  录入一个格点的原始码（由前端给出原始码）
* @param  owner 发起的前端
* @param  pi    压力点下标
* @param  ti    温度点下标
* @param  raw   滤波后的原始码
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE / APP_CAL_ERR_DATA
* @note   校验：本行已录入的相邻压力点严格递增且都已设定；所有温度行内相邻的已录入
*         原始码方向一致（升、降都可，由第一对录入的点决定）且跨度 ≥ SENSOR_CAL_MIN_SPAN。
*         校验不通过时不录入。重复录入同一格点时按新值覆盖，格点数不变。
*/
app_cal_status_t app_cal_capture(app_cal_owner_t owner, uint8_t pi, uint8_t ti, int32_t raw);

/**
* @brief  取最近一次失败的原因
* @retval app_cal_fail_t
*/
app_cal_fail_t app_cal_last_fail(void);

/**
* @brief  开始一次稳定采集（不需要会话）
* @param  src        数据源
* @param  timeout_ms 等待上限，ms
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_BUSY
* @note   原始码：连续 5 个新样本极差 ≤ 5000 计数视为稳定。
*         温度：连续 10 个新样本极差 ≤ 1.0 ℃ 视为稳定（GX1832 每 1 s 一个样本）。
*         “新样本”指采集开始之后更新的样本。
*/
app_cal_status_t app_cal_acquire_start(app_cal_source_t src, uint32_t timeout_ms);

/**
* @brief  推进一次稳定采集
* @param  value 输出：稳定后的值（APP_CAL_OK 时有效）
* @retval APP_CAL_OK 已稳定
* @retval APP_CAL_BUSY 等待中，继续调用
* @retval APP_CAL_ERR_TIMEOUT 超时
* @retval APP_CAL_ERR_DATA 温度源失效（APP_CAL_FAIL_SOURCE）
* @retval APP_CAL_ERR_STATE 没有正在进行的采集
* @note   前端在自己的周期循环里调用。原始值过期时继续等到超时；温度失效立即失败。
*         采集结束（任何非 BUSY 返回）后需要重新 acquire_start 才能再次采集。
*/
app_cal_status_t app_cal_acquire_poll(int32_t *value);

/**
* @brief  阻塞式稳定采集（app_cal_acquire_start + poll 的封装）
* @param  src        数据源
* @param  timeout_ms 等待上限，ms
* @param  value      输出：稳定后的值
* @retval 同 app_cal_acquire_poll()
* @note   只能在线程上下文调用；等待期间每 20 ms 让出 CPU，最长阻塞 timeout_ms。
*/
app_cal_status_t app_cal_acquire_wait(app_cal_source_t src, uint32_t timeout_ms, int32_t *value);

/**
* @brief  放弃正在进行的独立稳定采集
* @retval 无
* @note   只用于取消 app_cal_acquire_start() 启动的采集（如菜单 AdL~AdH 采点中途取消），
*         不改变会话/网格；会话内的步进采集由 app_cal_abort() 停止。
*/
void app_cal_acquire_cancel(void);

/**
* @brief  当前标定会话的所有者（供互斥判断）
* @retval APP_CAL_OWNER_NONE 表示当前没有 app_cal 会话
*/
app_cal_owner_t app_cal_active_owner(void);

/**
* @brief  是否有标定活动（含菜单 AdL~AdH/P97 占用）
* @retval true=正在标定，485 写生产参数/恢复出厂应拒绝
* @note   app_cal 会话与菜单 AdL~AdH/P97 通过本接口双向互斥：AdL/P97 不纳入
*         app_cal 会话（AdL 支持 2 点，而 APP_CAL_M_MIN=3），但期间 app_cal_begin()
*         返回 APP_CAL_ERR_BUSY。
*/
bool app_cal_is_busy(void);

/**
* @brief  原子地申请菜单 AdL~AdH/P97 的标定占用
* @retval true=申请成功；false=已有 app_cal 会话或菜单标定占用
* @note   仅菜单线程调用；与 app_cal_begin() 在同一临界区互斥，申请成功后在退出路径
*         必须调用 app_cal_set_menu_cal_active(false)（或由统一退出路径清除）。
*/
bool app_cal_menu_cal_acquire(void);

/**
* @brief  设置/清除菜单 AdL~AdH/P97 的标定占用标志
* @param  active true=占用（优先用 app_cal_menu_cal_acquire），false=释放
* @retval 无
* @note   仅菜单线程调用；退出路径必须清除占用标志。
*/
void app_cal_set_menu_cal_active(bool active);

/**
* @brief  开始采集一个温度点：等温度稳定后自动录入
* @param  owner 发起的前端
* @param  ti    温度点下标
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE / APP_CAL_ERR_BUSY
* @note   非阻塞：成功后用 app_cal_temp_capture_poll() 推进。等待上限 30 min。
*/
app_cal_status_t app_cal_temp_capture_start(app_cal_owner_t owner, uint8_t ti);

/**
* @brief  推进温度点采集
* @retval APP_CAL_OK 已稳定且录入成功
* @retval APP_CAL_BUSY 等待中
* @retval APP_CAL_ERR_TIMEOUT 温度未稳定
* @retval APP_CAL_ERR_DATA 温度失效，或温度点次序/间距不合法（见 app_cal_last_fail()）
* @retval APP_CAL_ERR_STATE 没有正在进行的温度点采集
*/
app_cal_status_t app_cal_temp_capture_poll(void);

/**
* @brief  开始采集一个压力点：等原始码稳定后自动录入
* @param  owner 发起的前端
* @param  pi    压力点下标
* @param  ti    温度点下标
* @retval APP_CAL_OK / APP_CAL_ERR_PARAM / APP_CAL_ERR_STATE / APP_CAL_ERR_BUSY
* @retval APP_CAL_ERR_DATA 本行压力点未设定或没有递增（采样之前就返回，不必等 3 s）
* @note   非阻塞：成功后用 app_cal_point_capture_poll() 推进。等待上限 3 s。
*/
app_cal_status_t app_cal_point_capture_start(app_cal_owner_t owner, uint8_t pi, uint8_t ti);

/**
* @brief  推进压力点采集
* @retval APP_CAL_OK 已稳定且录入成功
* @retval APP_CAL_BUSY 等待中
* @retval APP_CAL_ERR_TIMEOUT 采样超时
* @retval APP_CAL_ERR_DATA 原始码方向/跨度不合法（见 app_cal_last_fail()），未录入
* @retval APP_CAL_ERR_STATE 没有正在进行的压力点采集
*/
app_cal_status_t app_cal_point_capture_poll(void);

/**
* @brief  拟合当前网格
* @param  model          输出：曲面模型（失败时内容不可用）
* @param  max_err_001mpa 输出：最大回代误差，0.001 MPa（可为 NULL）
* @retval SENSOR_CAL_OK / SENSOR_CAL_ERR_PARAM（无会话）/ SENSOR_CAL_ERR_DATA（未录满）
* @retval 其它 sensor_cal_status_t 错误码
* @note   网格必须已全部录满。温度行先按升序整理，再用 sensor_cal_fit_auto() 选阶拟合。
*         不修改参数，也不结束会话：前端可以先看拟合结果，再决定提交还是放弃。
*         耗时约 25~100 ms（48 MHz 软浮点，随网格大小）。
*/
sensor_cal_status_t app_cal_fit(sensor_cal_model_t *model, int32_t *max_err_001mpa);

/**
* @brief  提交模型：写入参数、清零零点（PV 清零值）、落盘，并结束会话
* @param  owner 发起的前端
* @param  model 模型（必须有效）
* @retval PARAM_OK / PARAM_ERR_FLASH / PARAM_ERR_VERIFY
* @retval PARAM_ERR_NO_DATA 无会话、会话属于别的前端，或模型无效（不写任何参数）
* @note   在 param_stage_lock() 暂存区写模型与零点并提交（Flash+回读成功才替换 RAM），
*         同步阻塞 3~5 ms，只能在线程上下文调用。无论落盘成功与否都会结束会话：
*         失败时 RAM 保持旧参数（本次运行继续用旧模型），成功后新模型生效。
*/
param_status_t app_cal_commit(app_cal_owner_t owner, const sensor_cal_model_t *model);

/**
* @brief  请求拟合（非阻塞）：只置请求，不执行传感器拟合
* @param  owner 发起的前端
* @retval APP_CAL_OK / APP_CAL_ERR_STATE / APP_CAL_ERR_BUSY（已有请求） /
*         APP_CAL_ERR_DATA（网格没录满，原因见 app_cal_last_fail()）
* @note   拟合链（sensor_cal_fit_auto）实测约 500~604 B 栈，放不进通信线程的 448 B 栈，
*         因此由 app_cal_service() 在菜单线程（768 B 栈）里执行。485 前端：本函数 →
*         周期轮询 app_cal_fit_result() → 成功后 app_cal_commit()。
*/
app_cal_status_t app_cal_fit_request(app_cal_owner_t owner);

/**
* @brief  执行挂起的拟合请求（由菜单线程每轮循环调用）
* @retval APP_CAL_OK 没有请求或拟合成功
* @retval APP_CAL_ERR_DATA 拟合失败
* @retval APP_CAL_ERR_STATE 会话已结束
* @note   只在菜单线程调用；没有请求时立即返回，开销可忽略。
*         结果保留到下一次请求，供 app_cal_fit_result() 读取。
*/
app_cal_status_t app_cal_service(void);

/**
* @brief  取拟合请求的结果
* @param  owner    请求拟合的前端
* @param  model    输出：模型指针（成功时有效，指向模块内静态缓存）
* @param  max_err  输出：最大回代误差，0.001 MPa（可为 NULL）
* @retval APP_CAL_OK 拟合完成且成功
* @retval APP_CAL_BUSY 还在等 app_cal_service() 执行
* @retval APP_CAL_ERR_DATA 拟合失败
* @retval APP_CAL_ERR_STATE 不是该前端的会话
*/
app_cal_status_t app_cal_fit_result(app_cal_owner_t owner,
                                    const sensor_cal_model_t **model,
                                    int32_t *max_err_001mpa);

#if defined(DPS_USING_CAL_SELFTEST) && (DPS_USING_CAL_SELFTEST != 0)
/**
* @brief  接口层自检：按上位机前端的用法走一遍接口（显式给温度和原始码，不让设备采样）
* @retval 无
* @note   不调用 app_cal_commit()，不写 Flash。结果打印到 RTT：cal api: PASS/FAIL。
*/
void app_cal_selftest(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* APP_CAL_H */
