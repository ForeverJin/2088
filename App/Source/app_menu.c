/************************************************************************************************/
/**
* @file               app_menu.c
* @author             2088 Project
* @brief              参数设置菜单实现（3 键：SET/UP/DOWN，按键消抖/短长按/连发加速）。
*                     当前版本无显示器件：操作结果通过 RTT 日志反馈，
*                     数码管及其驱动已从本工程移除。
*
**************************************************************************************************
* @attention
* 交互状态机（密码页 + 参数设置页 + 标定页），按键为 SET/UP/DOWN 三个：
*   NORMAL   --短按SET--> SELECT(密码页, P01)；有锁存报警且 P7=0 时先手动复位报警
*   SELECT   --UP/DOWN--> 选择 P01…P99（连续编号；未定义的编号可选中但不执行动作）
*   SELECT   --短按SET--> EDIT（参数页）/ P8 保存 / P98 零点 /
*                         P99 三点标定（FIT=0）/ P97 拟合标定（FIT=1）/ P96 温度补偿标定（FIT=1）
*   SELECT   --长按SET 或 30s 超时--> NORMAL
*   EDIT     --UP/DOWN--> 直接调值（短按 ±1，按住 0.5 s 后连发并加速，越界夹紧）
*   EDIT     --短按SET--> 写回参数并立即 param_save()，成功后直接回 SELECT；失败提示后回 SELECT
*   EDIT     --长按SET 或 30s 超时--> NORMAL
*   FEEDBACK --800ms--> SELECT（参数保存/P8/P98/P99/P97 结果）
*
*   不再按位编辑：UP/DOWN 每次调整整个值。按住 0.5 s 后每 100 ms 连发；
*   按住 2 s/4 s/6 s 后步进自动升为 10/100/1000。2 位小数参数（P5/P6/P16）
*   按 0.01 存储，初始步进 1 即 0.01。
*
*   短按 SET 在释放时判定；长按 SET 在按住满 1 s 时立即执行，释放后不再补短按。
*   正常态短按 SET：有锁存报警且 P7=0（手动恢复模式）时调用 app_alarm_confirm()，
*   否则进入密码页；P7=1 时报警自动恢复，短按 SET 始终进菜单。
*
*   **DPS_USING_SENSOR_FIT 编译期二选一**：
*     - 0：P99 三点标定（下面的 CAL_EDIT），P96/P97 未定义；
*     - 1：P97 多点拟合标定（FIT_EDIT）与 P96 温度补偿标定（TCAL_EDIT），P99 未定义。
*   三种标定共用同一组模型字段：P99 只写 cal_raw[]/cal_pressure[]，P97/P96 只写曲面模型；
*   后做的标定覆盖先做的。运行期 FIT=1 时模型优先，模型无效时回退三点。
*
*   P99 三点标定（对照参考工程的操作习惯，仅 FIT=0）：
*     SELECT(P99) --短按SET--> CAL_EDIT
*     每点进入后直接编辑该点压力值；
*     UP/DOWN --调压力（短按 0.01 MPa，按住 0.5 s 后连发并加速）
*     SET     --采样当前原始值，保存该点并进入下一点
*     第三点 SET 后统一校验三点，通过才写回参数并保存；失败返回 E-4，原标定不变。
*     结果日志后回 SELECT（密码页）；CAL_EDIT --长按SET--> NORMAL（取消）；
*     标定页不参与 30s 超时。
*
*   P97 拟合标定（仅 FIT=1，单温度 N=1）：
*     SELECT(P97) --短按SET--> FIT_EDIT(FIT_COUNT)
*     UP/DOWN 选压力点数 M（3~8），SET 开始第 1 点；
*     UP/DOWN 调压力（短按 0.01 MPa，按住 0.5 s 后连发并加速）；SET 后等待测量线程产生
*     新样本，最近 5 个新样本极差 ≤ 5000 计数（约 0.5 s）后才保存并进入下一点；
*     3 s 内未稳定打印超时日志，停留当前点；
*     最后一点 SET 后调用 sensor_cal_fit_single()，通过才写模型字段并保存；
*     拟合失败返回 E-4，原模型不变；采样失败打印日志并停留当前点；
*     长按 SET 取消并回正常运行态；标定页不参与 30s 超时。
*     已有温度补偿模型（n>1）时照常执行，直接覆盖为单温度模型。
*
*   P96 温度补偿标定（仅 FIT=1，M 个压力点 × N 个温度点，N=2~7）：
*     本文件只是按键前端，网格、校验、稳定判定、拟合、落盘都在 app_cal 接口层（app_cal.h）。
*     SELECT(P96) --短按SET--> TCAL_EDIT(TCAL_COUNT_M)；PT100 无效时不进入（E-3）
*     UP/DOWN 选压力点数 M（3~8），SET；UP/DOWN 选温度点数 N（2~7），SET 开启会话；
*     每个温度点：恒温后按 SET，非阻塞等待 PT100 温度稳定（10 个新样本极差 ≤ 1.0 ℃），
*                 自动记录 t[j]，进入本行第 1 个压力点；
*     每个压力点：第 1 个温度点用 UP/DOWN 输入压力，其余行压力固定；按 SET 后非阻塞等待
*                 原始码稳定并录入（同 P97 的 5 样本 / 5000 计数口径）；
*     全部录满后 app_cal_fit() 拟合、打印网格（每点一行 cal: p,t,u）、app_cal_commit() 保存；
*     逐点校验失败（温度次序/间距、压力递增、原始码方向/跨度）或等待超时：只打 RTT 日志并
*     停留原处，按 SET 可重试 —— 不进入 E-n 提示态，以免丢掉已采好的温度行；
*     拟合失败释放会话并返回 E-4；长按 SET 取消（app_cal_abort）并回正常运行态；
*     标定页不参与 30s 超时。温度可以升温或降温采集，拟合前由 app_cal 整理成升序。
*
* 菜单线程是参数 RAM 的唯一写者；测量线程只读参数。
* 参数页确定即 param_save() 写 Flash；P8 保留为“保存全部”的命令项。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <rthw.h>
#include <stddef.h>
#include "app_menu.h"
#include "param.h"
#include "sensor.h"
#include "app_cal.h"
#include "app_alarm.h"

/*-------------------------------------------defines--------------------------------------------*/
#if DPS_USING_SENSOR_FIT
#define MENU_THREAD_STACK_SIZE          (768)       /* 栈预算 = callgraph 最深调用链 + 64 B（中断栈帧 32 B +
                                                    * PendSV 保存 r4-r11 的 32 B）+ 余量。最深链是 P96 收尾：
                                                    * menu_tcal_finish → app_cal_fit → sensor_cal_fit_auto */
#else
#define MENU_THREAD_STACK_SIZE          (384)       /* 链接器 callgraph 实测最深 252 B，留 132 B 余量 */
#endif
#define MENU_THREAD_PRIORITY            (15)        /* 低于main(10)，高于app(20) */
#define MENU_THREAD_TIMESLICE           (10)
#define MENU_SCAN_PERIOD_MS             (10U)

/* 以下时间单位为 10 ms 扫描节拍 */
#define MENU_LONG_PRESS_TICKS           (100U)      /* 1000 ms */
#define MENU_REPEAT_DELAY_TICKS         (50U)       /* 按住 500 ms 后开始连发 */
#define MENU_REPEAT_PERIOD_TICKS        (10U)       /* 连发间隔 100 ms */
#define MENU_REPEAT_STEP1_TICKS         (200U)      /* 按住 2 s 后步进升为 10 */
#define MENU_REPEAT_STEP2_TICKS         (400U)      /* 按住 4 s 后步进升为 100 */
#define MENU_REPEAT_STEP3_TICKS         (600U)      /* 按住 6 s 后步进升为 1000 */
#define MENU_IDLE_TIMEOUT_TICKS         (3000U)     /* 无操作 30 s 退出 */
#define MENU_FEEDBACK_TICKS             (80U)       /* 操作结果提示 800 ms */

#define MENU_ITEM_FLAG_ACTION           (0x01U)     /* P8：命令项，不进入编辑 */
#define MENU_ITEM_FLAG_CALIBRATION      (0x02U)     /* P99：三点标定入口 */
#define MENU_ITEM_FLAG_ZERO             (0x04U)     /* P98：零点清零，不进入编辑 */
#define MENU_ITEM_FLAG_FIT              (0x08U)     /* P97：多点拟合标定入口（仅 FIT=1） */
#define MENU_ITEM_FLAG_TCAL             (0x10U)     /* P96：温度补偿标定入口（仅 FIT=1） */
#define MENU_ITEM_OFFSET_NONE           (0xFFFFU)

/* 密码页可选编号范围：P1~P99 连续，UP/DOWN 逐个递增/递减，不再从 P18 直接跳到 P98。
 * 表内未定义的编号（P19~P97）只参与选择，SET 不执行任何动作。 */
#define MENU_NUMBER_MIN                 (1U)
#define MENU_NUMBER_MAX                 (99U)

#if DPS_USING_SENSOR_FIT
/* P97 拟合标定：单温度多点（N=1），M=3~8。 */
#define APP_MENU_FIT_POINTS_MIN         (3U)
#define APP_MENU_FIT_POINTS_MAX         (8U)
#define APP_MENU_FIT_POINTS_DEFAULT     (5U)

/* SET 确认之后等待新样本并确认稳定；稳定判定在 app_cal_acquire_wait() 里，这里是超时时间。 */
#define MENU_FIT_SAMPLE_TIMEOUT_MS      (3000U)

/* P96 温度补偿标定：M 个压力点 × N 个温度点。M 的范围与 P97 共用；N=2~7，默认 3。 */
#define APP_MENU_TCAL_N_MIN             (2U)
#define APP_MENU_TCAL_N_MAX             (APP_CAL_N_MAX)
#define APP_MENU_TCAL_N_DEFAULT         (3U)
#endif

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  菜单项元数据
* @note   min/max/decimals 是待产品确认的工程假设（说明书 Q-09 未给出范围/显示位数），
*         后续确认后只改本表。P5/P6 的单位随 P9 变化（0.01 MPa 或 0.01 t），
*         P16 恒为 0.01 MPa，三者统一按 2 位小数显示与编辑。
*/
typedef struct
{
    uint8_t  number;                                /**< P 编号 1~99（仅表内列出的编号有定义） */
    uint16_t offset;                                /**< dps_param_t 字段偏移；动作项为 NONE */
    int32_t  min_value;                             /**< 最小值 */
    int32_t  max_value;                             /**< 最大值，同时决定可选数字位 */
    uint8_t  decimals;                              /**< 显示小数位 */
    uint8_t  flags;                                 /**< MENU_ITEM_FLAG_ACTION */
} menu_item_t;

/**
* @brief  菜单状态
*/
typedef enum
{
    MENU_STATE_NORMAL = 0,                          /**< 正常运行态（无显示） */
    MENU_STATE_SELECT,                              /**< 密码页：选择参数号 */
    MENU_STATE_EDIT,                                /**< 参数设置页：按位编辑 */
    MENU_STATE_CAL_EDIT,                            /**< 三点标定：A/B/C 逐点编辑，SET 确认 */
    MENU_STATE_FIT_EDIT,                            /**< 拟合标定：选点数 + 逐点编辑，SET 采样 */
    MENU_STATE_TCAL_EDIT,                           /**< 温度补偿标定：选 M/N + 逐温度点、逐压力点采样 */
    MENU_STATE_FEEDBACK                             /**< 操作结果提示，短暂停留后回密码页 */
} menu_state_t;

/*-------------------------------------------variables------------------------------------------*/
#define MENU_ITEM(p, field, min, max, decimals) \
    { (uint8_t)(p), (uint16_t)offsetof(dps_param_t, field), (int32_t)(min), (int32_t)(max), \
      (uint8_t)(decimals), 0U }

#define MENU_ACTION_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_ACTION }

#define MENU_CALIBRATION_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_CALIBRATION }

#define MENU_ZERO_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_ZERO }

#define MENU_FIT_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_FIT }

#define MENU_TCAL_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_TCAL }

/* P1~P18 顺序排列；P8 为保存命令；P98 为零点清零、P99 为三点标定入口（说明书之外的工程约定） */
/* 密码页按编号 P1~P99 连续选择，本表只列有定义的项；其余编号由 menu_current_item() 返回 NULL。 */
static const menu_item_t s_menu_items[] =
{
    MENU_ITEM(1U,  detect1_sensitivity,     0, 9999, 0U),   /* 比例参数；P9=1 时 kg */
    MENU_ITEM(2U,  detect2_sensitivity,     0, 9999, 0U),   /* 比例参数；P9=1 时 kg */
    MENU_ITEM(3U,  detect1_delay_s,         0, 999,  0U),   /* 秒 */
    MENU_ITEM(4U,  detect2_delay_s,         0, 999,  0U),   /* 秒 */
    MENU_ITEM(5U,  overload_upper,          0, 9999, 2U),   /* 0.01 MPa / 0.01 t，0=关闭 */
    MENU_ITEM(6U,  overload_lower,          0, 9999, 2U),   /* 0.01 MPa / 0.01 t，0=关闭 */
    MENU_ITEM(7U,  alarm_auto_recover,      0, 1,    0U),   /* 0=手动 1=自动 */
    MENU_ACTION_ITEM(8U),                                       /* 保存全部参数 */
    MENU_ITEM(9U,  display_mode,            0, 1,    0U),   /* 0=压力 1=重量 */
    MENU_ITEM(10U, cylinder_diameter_mm,    0, 999,  0U),   /* mm */
    MENU_ITEM(11U, cylinder_count,          0, 99,   0U),   /* 支 */
    MENU_ITEM(12U, elevator_accel_ratio,    0, 2000, 0U),   /* 千分比倍率，1000=1.0 */
    MENU_ITEM(13U, platform_weight,         0, 9999, 0U),   /* 平台自重 kg */
    MENU_ITEM(14U, reserved_p14,            0, 9999, 0U),   /* 保留 */
    MENU_ITEM(15U, reserved_p15,            0, 9999, 0U),   /* 保留 */
    MENU_ITEM(16U, limit_pressure,          0, 9999, 2U),   /* 0.01 MPa，0=关闭 */
    MENU_ITEM(17U, filter_time,             0, 999,  0U),   /* ×20 ms */
    MENU_ITEM(18U, relay_polarity,          0, 1,    0U),   /* 0=常闭 1=常开 */
    MENU_ZERO_ITEM(98U),                                        /* 零点清零：采集当前压力存为 DIFF */
#if DPS_USING_SENSOR_FIT
    MENU_TCAL_ITEM(96U),                                        /* 温度补偿标定：M×N 网格，经 app_cal 接口 */
    MENU_FIT_ITEM(97U),                                         /* 多点拟合标定：选 M + 逐点采样 */
#else
    MENU_CALIBRATION_ITEM(99U),                                 /* 三点标定：编辑压力 + 采样 ADC */
#endif
};

#define MENU_ITEM_COUNT ((uint8_t)(sizeof(s_menu_items) / sizeof(s_menu_items[0])))

static struct rt_thread s_menu_thread;
static rt_uint8_t       s_menu_stack[MENU_THREAD_STACK_SIZE];

static menu_state_t     s_state = MENU_STATE_NORMAL;
static uint8_t          s_number = MENU_NUMBER_MIN; /* 密码页当前选中的参数号 1~99 */
static int32_t          s_edit_value = 0;
static uint16_t         s_state_ticks = 0U;
static uint16_t         s_feedback_ticks = 0U;

/* 三点标定：进入 P99 时从参数拷贝，全部完成后才整体写回并保存；
 * 中途取消（长按 SET）丢弃局部缓冲，不破坏已有标定。
 * 标定页无 30 s 超时，只能通过第三点 SET 完成或长按 SET 取消退出。 */
static uint8_t          s_cal_index = 0U;
static int32_t          s_cal_pressure[PARAM_CAL_POINTS];
static int32_t          s_cal_raw[PARAM_CAL_POINTS];

#if DPS_USING_SENSOR_FIT
/* P97 拟合标定：局部缓冲，完成/取消后丢弃；只有拟合并保存成功才写参数。
 * 单温度（N=1），M=3~8。带温度的 M×N 标定是 P96，走 app_cal 接口，不在这里。 */
typedef enum
{
    MENU_FIT_COUNT = 0,                             /**< 选压力点数 M */
    MENU_FIT_POINT                                  /**< 逐点编辑并采样 */
} menu_fit_phase_t;

static menu_fit_phase_t s_fit_phase = MENU_FIT_COUNT;
static uint8_t          s_fit_count = APP_MENU_FIT_POINTS_DEFAULT;
static uint8_t          s_fit_index = 0U;
static int32_t          s_fit_p[APP_MENU_FIT_POINTS_MAX];
static int32_t          s_fit_raw[APP_MENU_FIT_POINTS_MAX];

/* P96 温度补偿标定：本文件只是按键前端，网格、校验、拟合、落盘都在 app_cal；
 * 这里只记阶段和下标，不保存标定数据。 */
typedef enum
{
    MENU_TCAL_COUNT_M = 0,                         /**< 选压力点数 M */
    MENU_TCAL_COUNT_N,                             /**< 选温度点数 N */
    MENU_TCAL_TEMP,                                /**< 当前温度点：恒温后按 SET 开始采温度 */
    MENU_TCAL_TEMP_WAIT,                           /**< 正在等待温度稳定 */
    MENU_TCAL_POINT,                               /**< 当前压力点：j=0 时编辑压力，按 SET 采样 */
    MENU_TCAL_POINT_WAIT                           /**< 正在等待原始码稳定 */
} menu_tcal_phase_t;

static menu_tcal_phase_t s_tcal_phase = MENU_TCAL_COUNT_M;
static uint8_t           s_tcal_m = APP_MENU_FIT_POINTS_DEFAULT;
static uint8_t           s_tcal_n = APP_MENU_TCAL_N_DEFAULT;
static uint8_t           s_tcal_ti = 0U;           /* 当前温度点下标 */
static uint8_t           s_tcal_pi = 0U;           /* 当前压力点下标 */
#endif

/* 按键长按/连发状态 */
static bool             s_set_wait_release = false;
static bool             s_set_handled = false;
static uint16_t         s_set_ticks = 0U;
static bool             s_up_held = false;
static bool             s_down_held = false;
static uint16_t         s_up_ticks = 0U;
static uint16_t         s_down_ticks = 0U;

/*-------------------------------------------functions------------------------------------------*/
static int32_t *menu_field_ptr(const menu_item_t *item);
static void menu_enter_normal(void);
static void menu_enter_select(bool reset_index);
static void menu_enter_edit(void);
static void menu_edit_adjust(int32_t direction, int32_t step);
static void menu_enter_cal(void);
static void menu_cal_cancel(void);
static void menu_cal_confirm_point(void);
static void menu_cal_adjust(int32_t direction, int32_t step);
#if DPS_USING_SENSOR_FIT
static void menu_enter_fit(void);
static void menu_fit_adjust(int32_t direction, int32_t step);
static void menu_fit_confirm(void);
static void menu_fit_finish(void);
static void menu_fit_cancel(void);
static void menu_enter_tcal(void);
static void menu_tcal_adjust(int32_t direction, int32_t step);
static void menu_tcal_confirm(void);
static void menu_tcal_poll(void);
static void menu_tcal_finish(void);
static void menu_tcal_cancel(void);
#endif
static void menu_report_error(int code);
static void menu_select_next(bool log);
static void menu_select_prev(bool log);
static int32_t menu_repeat_step(uint16_t held_ticks);
static void menu_handle_up_down(int32_t direction, int32_t step, bool log);
static void menu_set_short(void);
static void menu_set_long(void);
static void menu_do_save(void);
static void menu_do_zero(void);
static void menu_process_keys(void);
static void menu_update_state(void);
static void menu_thread_entry(void *parameter);

/**
* @brief  取得菜单项对应的参数字段指针
* @param  item 菜单项（必须不是动作项）
* @retval int32_t* 指向 param_get() 工作副本中的字段
*/
static int32_t *menu_field_ptr(const menu_item_t *item)
{
    return (int32_t *)((uint8_t *)param_get() + item->offset);
}

/**
* @brief  按当前选中的参数号查找菜单项
* @retval 找到返回菜单项指针；P19~P97 等未定义编号返回 RT_NULL
* @note   密码页编号范围是 P1~P99，但参数表只列有定义的项，因此用线性查找。
*         表只有 20 项，且在菜单线程里调用，开销可忽略。
*/
static const menu_item_t *menu_current_item(void)
{
    uint8_t i;

    for (i = 0U; i < MENU_ITEM_COUNT; i++)
    {
        if (s_menu_items[i].number == s_number)
        {
            return &s_menu_items[i];
        }
    }

    return RT_NULL;
}

/**
* @brief  进入正常运行态
* @retval 无
*/
static void menu_enter_normal(void)
{
    s_state = MENU_STATE_NORMAL;
    s_state_ticks = 0U;
    rt_kprintf("menu: exit to normal\r\n");
}

/**
* @brief  进入密码页（参数选择页）
* @param  reset_index true=从 P1 开始（由正常运行态进入时）
* @retval 无
*/
static void menu_enter_select(bool reset_index)
{
    if (reset_index)
    {
        s_number = MENU_NUMBER_MIN;
    }

    s_state = MENU_STATE_SELECT;
    s_state_ticks = 0U;
    rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_number);
}

/**
* @brief  进入参数设置页：把当前字段值拷到局部编辑变量
* @retval 无
* @note   字段值超出范围时先夹紧；UP/DOWN 直接调整整个值，不再按位编辑。
*/
static void menu_enter_edit(void)
{
    const menu_item_t *item = menu_current_item();
    int32_t *field;

    if (item == RT_NULL)
    {
        return;                     /* 未定义编号：不进入编辑 */
    }

    field = menu_field_ptr(item);

    s_edit_value = *field;
    if (s_edit_value < item->min_value)
    {
        s_edit_value = item->min_value;
    }
    if (s_edit_value > item->max_value)
    {
        s_edit_value = item->max_value;
    }

    s_state = MENU_STATE_EDIT;
    s_state_ticks = 0U;

    rt_kprintf("menu: edit P%02u value=%d\r\n",
               (unsigned int)item->number, (int)s_edit_value);
}

/**
* @brief  进入三点标定：把参数中的标定数据拷到局部缓冲，从第 1 点开始编辑
* @retval 无
* @note   局部缓冲保证中途取消不会破坏已有标定；第三点确认并校验通过后才整体写回。
*         已标定过的设备重新进入时直接沿用上一点的标定压力，现场只需按实际压力微调。
*/
static void menu_enter_cal(void)
{
    const dps_param_t *param = param_get();
    uint8_t i;

    for (i = 0U; i < PARAM_CAL_POINTS; i++)
    {
        s_cal_pressure[i] = param->cal_pressure[i];
        s_cal_raw[i] = param->cal_raw[i];

        if (s_cal_pressure[i] < 0)
        {
            s_cal_pressure[i] = 0;
        }
        if (s_cal_pressure[i] > SENSOR_PRESSURE_MAX)
        {
            s_cal_pressure[i] = SENSOR_PRESSURE_MAX;
        }
    }

    s_cal_index = 0U;
    s_edit_value = s_cal_pressure[0];
    s_state = MENU_STATE_CAL_EDIT;
    s_state_ticks = 0U;

    rt_kprintf("menu: cal point A, pressure=%d\r\n", (int)s_edit_value);
}

/**
* @brief  取消本次标定，丢弃局部缓冲并回到正常运行态
* @retval 无
*/
static void menu_cal_cancel(void)
{
    rt_kprintf("menu: calibration cancelled\r\n");
    menu_enter_normal();
}

/**
* @brief  标定编辑态按方向键：调整当前点压力值
* @param  direction >0=上，<0=下
* @param  step      本次步进（1/10/100/1000，按住加速）
* @retval 无
* @note   结果夹紧到 [0, SENSOR_PRESSURE_MAX]，靠近边界时不会跨过目标值。
*/
static void menu_cal_adjust(int32_t direction, int32_t step)
{
    int32_t next = s_edit_value + ((direction > 0) ? step : -step);

    if (next < 0)
    {
        next = 0;
    }
    if (next > SENSOR_PRESSURE_MAX)
    {
        next = SENSOR_PRESSURE_MAX;
    }

    s_edit_value = next;
    s_state_ticks = 0U;
}

/**
* @brief  标定编辑态 SET：采样当前 ADC 作为该点原始值，并进入下一点
* @retval 无
* @note   采样不访问总线，只取测量线程维护的最近原始值，避免与测量线程争用 SCK/DOUT。
*         采样失败打印 sample failed 日志并停留当前点；三点不自洽（压力非递增/原始值非单调）
*         记录 E-4 且不写 RAM/Flash；第三点通过后统一写回并保存。
*/
static void menu_cal_confirm_point(void)
{
    dps_param_t *param;
    param_status_t status;
    int32_t raw;
    rt_base_t level;
    uint8_t i;

    s_state_ticks = 0U;

    if (sensor_get_last_raw(&raw) != SENSOR_OK)
    {
        rt_kprintf("menu: cal point %c sample failed\r\n", (char)('A' + s_cal_index));
        return;
    }

    s_cal_pressure[s_cal_index] = s_edit_value;
    s_cal_raw[s_cal_index] = raw;

    rt_kprintf("menu: cal point %c raw=%d pressure=%d\r\n",
               (char)('A' + s_cal_index), (int)raw, (int)s_edit_value);

    if (s_cal_index < (uint8_t)(PARAM_CAL_POINTS - 1U))
    {
        /* 进入下一点：沿用该点原有标定压力 */
        s_cal_index++;
        s_edit_value = s_cal_pressure[s_cal_index];
        s_state_ticks = 0U;

        rt_kprintf("menu: cal point %c, pressure=%d\r\n",
                   (char)('A' + s_cal_index), (int)s_edit_value);
        return;
    }

    if (!sensor_calibration_valid_arrays(s_cal_raw, s_cal_pressure))
    {
        rt_kprintf("menu: calibration invalid (raw monotonic / pressure increasing)\r\n");
        menu_report_error(4);
        return;
    }

    param = param_get();
    level = rt_hw_interrupt_disable();
    for (i = 0U; i < PARAM_CAL_POINTS; i++)
    {
        param->cal_raw[i] = s_cal_raw[i];
        param->cal_pressure[i] = s_cal_pressure[i];
    }
    /* 新标定生效后旧零点失效，一并清零，避免与新标定叠加。
     * 曲面模型字段与三点数据独立存放，这里不改动（P99 与 P97 各写各的）。 */
    param->zero_offset = 0;
    rt_hw_interrupt_enable(level);

    rt_kprintf("menu: calibration complete, saving\r\n");

    status = param_save();
    if (status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_enter_select(false);
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)status);
        menu_report_error((int)status);
    }
}

#if DPS_USING_SENSOR_FIT
/**
* @brief  进入 P97 拟合标定：默认 5 点，先选点数
* @retval 无
* @note   局部缓冲在完成/取消后丢弃；只有拟合并保存成功才写参数。
*/
static void menu_enter_fit(void)
{
    s_fit_phase = MENU_FIT_COUNT;
    s_fit_count = APP_MENU_FIT_POINTS_DEFAULT;
    s_fit_index = 0U;
    s_edit_value = 0;
    s_state = MENU_STATE_FIT_EDIT;
    s_state_ticks = 0U;

    rt_kprintf("menu: fit cal, points=%u\r\n", (unsigned int)s_fit_count);
}

/**
* @brief  取消拟合标定，丢弃局部缓冲并回到正常运行态
* @retval 无
*/
static void menu_fit_cancel(void)
{
    rt_kprintf("menu: fit cal cancelled\r\n");
    menu_enter_normal();
}

/**
* @brief  拟合标定 UP/DOWN：选点数或调整当前点压力
* @param  direction >0=上，<0=下
* @param  step      本次步进（逐点阶段 1/10/100/1000；选点数阶段固定 ±1）
* @retval 无
*/
static void menu_fit_adjust(int32_t direction, int32_t step)
{
    if (s_fit_phase == MENU_FIT_COUNT)
    {
        int32_t next = (int32_t)s_fit_count + ((direction > 0) ? 1 : -1);

        if ((next >= (int32_t)APP_MENU_FIT_POINTS_MIN) &&
            (next <= (int32_t)APP_MENU_FIT_POINTS_MAX))
        {
            s_fit_count = (uint8_t)next;
        }
    }
    else
    {
        int32_t next = s_edit_value + ((direction > 0) ? step : -step);

        if (next < 0)
        {
            next = 0;
        }
        if (next > SENSOR_PRESSURE_MAX)
        {
            next = SENSOR_PRESSURE_MAX;
        }

        s_edit_value = next;
    }

    s_state_ticks = 0U;
}

/**
* @brief  等待 SET 确认之后的新样本并确认稳定
* @param  raw 输出：稳定后的滤波原始码
* @retval true=采到稳定值；false=超时/采集被占用
* @note   稳定判定在 app_cal_acquire_wait()：只接受 SET 之后的新样本，最近 5 个新样本的
*         极差 ≤ 5000 计数才返回。等待期间菜单线程用 mdelay 让出 CPU（idle 正常喂狗）。
*/
static bool menu_fit_wait_sample(int32_t *raw)
{
    return (app_cal_acquire_wait(APP_CAL_SRC_RAW, MENU_FIT_SAMPLE_TIMEOUT_MS, raw) == APP_CAL_OK);
}

/**
* @brief  拟合标定 SET：选点数阶段开始逐点；逐点阶段采样并进入下一点/完成
* @retval 无
* @note   采样只读 sensor_get_last_raw_with_tick()，不访问 CS1237 总线；
*         SET 之前的旧快照不采用，必须等到新样本稳定后才翻页。
*/
static void menu_fit_confirm(void)
{
    int32_t raw;

    s_state_ticks = 0U;

    if (s_fit_phase == MENU_FIT_COUNT)
    {
        if ((s_fit_count < APP_MENU_FIT_POINTS_MIN) ||
            (s_fit_count > APP_MENU_FIT_POINTS_MAX))
        {
            return;
        }

        s_fit_phase = MENU_FIT_POINT;
        s_fit_index = 0U;
        s_edit_value = 0;

        rt_kprintf("menu: fit point 1/%u\r\n", (unsigned int)s_fit_count);
        return;
    }

    rt_kprintf("menu: fit point %u sampling\r\n",
               (unsigned int)(s_fit_index + 1U));

    if (!menu_fit_wait_sample(&raw))
    {
        rt_kprintf("menu: fit point %u sample timeout\r\n",
                   (unsigned int)(s_fit_index + 1U));
        return;
    }

    s_fit_p[s_fit_index] = s_edit_value;
    s_fit_raw[s_fit_index] = raw;

    rt_kprintf("menu: fit point %u raw=%d pressure=%d\r\n",
               (unsigned int)(s_fit_index + 1U), (int)raw, (int)s_edit_value);

    if ((uint8_t)(s_fit_index + 1U) < s_fit_count)
    {
        s_fit_index++;
        s_edit_value = 0;

        rt_kprintf("menu: fit point %u/%u\r\n",
                   (unsigned int)(s_fit_index + 1U), (unsigned int)s_fit_count);
        return;
    }

    menu_fit_finish();
}

/**
* @brief  最后一点确认后拟合并保存
* @retval 无
* @note   拟合失败返回 E-4，不写任何参数；保存失败返回 E-1/E-2，
*         RAM 中的新模型本次运行仍有效（与 P99 的落盘失败行为一致）。
*/
static void menu_fit_finish(void)
{
    sensor_cal_model_t model;
    sensor_cal_status_t fit_status;
    int32_t max_err = -1;
    param_status_t save_status;
    dps_param_t *param = param_get();

    fit_status = sensor_cal_fit_single(s_fit_p, s_fit_raw, s_fit_count, &model, &max_err);
    if (fit_status != SENSOR_CAL_OK)
    {
        rt_kprintf("menu: fit invalid (%d), err=%d\r\n", (int)fit_status, (int)max_err);
        menu_report_error(4);
        return;
    }

    rt_kprintf("menu: fit ok m=%u err=%d, saving\r\n",
               (unsigned int)model.m, (int)max_err);

    sensor_cal_model_store(param, &model);
    param->zero_offset = 0;                 /* 新拟合生效后旧零点清零（与 P99 一致） */

    save_status = param_save();
    if (save_status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_enter_select(false);
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)save_status);
        menu_report_error((int)save_status);
    }
}

/*------------------------------------------P96 温度补偿标定--------------------------------------*/
/**
* @brief  把 app_cal 的失败原因翻译成 RTT 日志里的短文本
* @param  fail 失败原因
* @retval const char* 文本
*/
static const char *menu_tcal_fail_text(app_cal_fail_t fail)
{
    const char *text = "invalid data";

    switch (fail)
    {
    case APP_CAL_FAIL_PRESSURE_UNSET:  text = "pressure not set"; break;
    case APP_CAL_FAIL_PRESSURE_ORDER:  text = "pressure must increase"; break;
    case APP_CAL_FAIL_TEMP_ORDER:      text = "temperature order changed"; break;
    case APP_CAL_FAIL_TEMP_STEP:       text = "temperature too close, need >= 5.0C"; break;
    case APP_CAL_FAIL_RAW_DIRECTION:   text = "raw direction changed"; break;
    case APP_CAL_FAIL_RAW_SPAN:        text = "raw span too small"; break;
    case APP_CAL_FAIL_SOURCE:          text = "temperature invalid"; break;
    case APP_CAL_FAIL_INCOMPLETE:      text = "grid incomplete"; break;
    default: break;
    }

    return text;
}

/**
* @brief  打印一步采集失败的原因
* @param  stage  阶段名（"temp" / "point"）
* @param  status app_cal 返回的状态
* @retval 无
* @note   逐点失败只打日志并停留原处，不进入 E-n 提示态：提示态会在 800 ms 后退回密码页，
*         那会丢掉已经采好的温度行。
*/
static void menu_tcal_log_fail(const char *stage, app_cal_status_t status)
{
    if (status == APP_CAL_ERR_TIMEOUT)
    {
        rt_kprintf("menu: tcal %s timeout, press SET to retry\r\n", stage);
    }
    else if (status == APP_CAL_ERR_DATA)
    {
        rt_kprintf("menu: tcal %s rejected: %s\r\n", stage, menu_tcal_fail_text(app_cal_last_fail()));
    }
    else
    {
        rt_kprintf("menu: tcal %s failed (%d)\r\n", stage, (int)status);
    }
}

/**
* @brief  进入 P96 温度补偿标定：先选压力点数 M
* @retval 无
* @note   温度点取自 PT100，温度源无效时不进入（E-3）。
*/
static void menu_enter_tcal(void)
{
    int32_t t_01c;

    if (!sensor_get_temperature(&t_01c))
    {
        rt_kprintf("menu: tcal unavailable, no temperature\r\n");
        menu_report_error(3);
        return;
    }

    s_tcal_phase = MENU_TCAL_COUNT_M;
    s_tcal_m = APP_MENU_FIT_POINTS_DEFAULT;
    s_tcal_n = APP_MENU_TCAL_N_DEFAULT;
    s_tcal_ti = 0U;
    s_tcal_pi = 0U;
    s_state = MENU_STATE_TCAL_EDIT;
    s_state_ticks = 0U;

    rt_kprintf("menu: tcal cal, points=%u temps=%u\r\n",
               (unsigned int)s_tcal_m, (unsigned int)s_tcal_n);
}

/**
* @brief  进入当前温度点：恒温后按 SET
* @retval 无
*/
static void menu_tcal_enter_temp(void)
{
    s_tcal_phase = MENU_TCAL_TEMP;
    s_state_ticks = 0U;

    rt_kprintf("menu: tcal temp %u/%u, soak then press SET\r\n",
               (unsigned int)(s_tcal_ti + 1U), (unsigned int)s_tcal_n);
}

/**
* @brief  进入当前温度行的某个压力点
* @param  pi 压力点下标
* @retval 无
* @note   压力值只在第 1 个温度点输入；后面的行沿用同一组压力，UP/DOWN 不再调整。
*/
static void menu_tcal_enter_point(uint8_t pi)
{
    const sensor_cal_grid_t *grid = app_cal_grid();

    s_tcal_pi = pi;
    s_tcal_phase = MENU_TCAL_POINT;
    s_state_ticks = 0U;

    if (s_tcal_ti == 0U)
    {
        s_edit_value = 0;
    }
    else
    {
        s_edit_value = (grid != RT_NULL) ? grid->p[pi] : 0;     /* 已固定，只用于日志 */
    }

    rt_kprintf("menu: tcal point %u-%u, pressure=%d\r\n",
               (unsigned int)(s_tcal_ti + 1U), (unsigned int)(pi + 1U), (int)s_edit_value);
}

/**
* @brief  温度补偿标定 UP/DOWN：选点数，或调整当前点压力（仅第 1 个温度点）
* @param  direction >0=上，<0=下
* @param  step      本次步进（逐点阶段 1/10/100/1000；选点数阶段固定 ±1）
* @retval 无
* @note   等待稳定的两个阶段、以及第 2 个以后的温度点忽略 UP/DOWN。
*/
static void menu_tcal_adjust(int32_t direction, int32_t step)
{
    int32_t next;

    if (s_tcal_phase == MENU_TCAL_COUNT_M)
    {
        next = (int32_t)s_tcal_m + ((direction > 0) ? 1 : -1);
        if ((next >= (int32_t)APP_MENU_FIT_POINTS_MIN) && (next <= (int32_t)APP_MENU_FIT_POINTS_MAX))
        {
            s_tcal_m = (uint8_t)next;
        }
    }
    else if (s_tcal_phase == MENU_TCAL_COUNT_N)
    {
        next = (int32_t)s_tcal_n + ((direction > 0) ? 1 : -1);
        if ((next >= (int32_t)APP_MENU_TCAL_N_MIN) && (next <= (int32_t)APP_MENU_TCAL_N_MAX))
        {
            s_tcal_n = (uint8_t)next;
        }
    }
    else if ((s_tcal_phase == MENU_TCAL_POINT) && (s_tcal_ti == 0U))
    {
        next = s_edit_value + ((direction > 0) ? step : -step);
        if (next < 0)
        {
            next = 0;
        }
        if (next > SENSOR_PRESSURE_MAX)
        {
            next = SENSOR_PRESSURE_MAX;
        }
        s_edit_value = next;
    }
    else
    {
        return;                                     /* 其它阶段忽略 */
    }

    s_state_ticks = 0U;
}

/**
* @brief  温度补偿标定 SET 短按：按阶段推进
* @retval 无
* @note   选点数阶段翻页；温度点/压力点阶段启动一步采集（非阻塞，由 menu_tcal_poll() 推进）；
*         等待稳定的两个阶段忽略。逐点校验失败只打日志并停留，不进入 E-n 提示态。
*/
static void menu_tcal_confirm(void)
{
    app_cal_status_t status;

    s_state_ticks = 0U;

    if (s_tcal_phase == MENU_TCAL_COUNT_M)
    {
        s_tcal_phase = MENU_TCAL_COUNT_N;
        rt_kprintf("menu: tcal points=%u temps=%u\r\n",
                   (unsigned int)s_tcal_m, (unsigned int)s_tcal_n);
        return;
    }

    if (s_tcal_phase == MENU_TCAL_COUNT_N)
    {
        status = app_cal_begin(APP_CAL_OWNER_MENU, s_tcal_m, s_tcal_n);
        if (status != APP_CAL_OK)
        {
            /* 菜单已把点数夹紧，走到这里只可能是另一个前端正在标定 */
            rt_kprintf("menu: tcal start failed (%d)\r\n", (int)status);
            menu_report_error(3);
            return;
        }

        s_tcal_ti = 0U;
        menu_tcal_enter_temp();
        return;
    }

    if (s_tcal_phase == MENU_TCAL_TEMP)
    {
        status = app_cal_temp_capture_start(APP_CAL_OWNER_MENU, s_tcal_ti);
        if (status != APP_CAL_OK)
        {
            menu_tcal_log_fail("temp", status);
            return;
        }

        s_tcal_phase = MENU_TCAL_TEMP_WAIT;
        rt_kprintf("menu: tcal temp %u sampling\r\n", (unsigned int)(s_tcal_ti + 1U));
        return;
    }

    if (s_tcal_phase != MENU_TCAL_POINT)
    {
        return;                                     /* 等待稳定的两个阶段：忽略 */
    }

    /* 压力值只在第 1 个温度点输入 */
    if (s_tcal_ti == 0U)
    {
        (void)app_cal_set_pressure(APP_CAL_OWNER_MENU, s_tcal_pi, s_edit_value);
    }

    status = app_cal_point_capture_start(APP_CAL_OWNER_MENU, s_tcal_pi, s_tcal_ti);
    if (status != APP_CAL_OK)
    {
        menu_tcal_log_fail("point", status);
        return;
    }

    s_tcal_phase = MENU_TCAL_POINT_WAIT;
    rt_kprintf("menu: tcal point %u-%u sampling\r\n",
               (unsigned int)(s_tcal_ti + 1U), (unsigned int)(s_tcal_pi + 1U));
}

/**
* @brief  推进等待中的采集（菜单线程每个 10 ms 节拍调用一次）
* @retval 无
* @note   温度稳定后进入本行第 1 个压力点；压力点录满后进入下一点、下一温度点或收尾。
*/
static void menu_tcal_poll(void)
{
    const sensor_cal_grid_t *grid;
    app_cal_status_t status;

    if (s_tcal_phase == MENU_TCAL_TEMP_WAIT)
    {
        status = app_cal_temp_capture_poll();
        if (status == APP_CAL_BUSY)
        {
            return;
        }

        s_tcal_phase = MENU_TCAL_TEMP;              /* 成败都先回到“等待 SET”，成功时再翻页 */
        if (status != APP_CAL_OK)
        {
            menu_tcal_log_fail("temp", status);
            return;
        }

        grid = app_cal_grid();
        rt_kprintf("menu: tcal temp %u = %d (0.1C)\r\n",
                   (unsigned int)(s_tcal_ti + 1U),
                   (grid != RT_NULL) ? (int)grid->t[s_tcal_ti] : 0);
        menu_tcal_enter_point(0U);
        return;
    }

    if (s_tcal_phase != MENU_TCAL_POINT_WAIT)
    {
        return;
    }

    status = app_cal_point_capture_poll();
    if (status == APP_CAL_BUSY)
    {
        return;
    }

    s_tcal_phase = MENU_TCAL_POINT;
    if (status != APP_CAL_OK)
    {
        menu_tcal_log_fail("point", status);
        return;
    }

    grid = app_cal_grid();
    rt_kprintf("menu: tcal point %u-%u raw=%d pressure=%d\r\n",
               (unsigned int)(s_tcal_ti + 1U), (unsigned int)(s_tcal_pi + 1U),
               (grid != RT_NULL) ? (int)grid->raw[s_tcal_pi][s_tcal_ti] : 0, (int)s_edit_value);

    if ((uint8_t)(s_tcal_pi + 1U) < s_tcal_m)
    {
        menu_tcal_enter_point((uint8_t)(s_tcal_pi + 1U));
    }
    else if ((uint8_t)(s_tcal_ti + 1U) < s_tcal_n)
    {
        s_tcal_ti++;
        menu_tcal_enter_temp();
    }
    else
    {
        menu_tcal_finish();
    }
}

/**
* @brief  最后一点录满后拟合并保存
* @retval 无
* @note   拟合失败：打印状态和误差，释放会话，返回 E-4，不写任何参数。
*         成功：打印阶数、最大回代误差和全部网格点（每点一行 cal: p,t,u，可直接存成 CSV），
*         再提交。保存失败返回 E-1/E-2，RAM 中的新模型本次运行仍有效。
*/
static void menu_tcal_finish(void)
{
    sensor_cal_model_t model;
    sensor_cal_status_t fit_status;
    param_status_t save_status;
    const sensor_cal_grid_t *grid;
    int32_t max_err = -1;
    uint8_t i;
    uint8_t j;

    fit_status = app_cal_fit(&model, &max_err);
    if (fit_status != SENSOR_CAL_OK)
    {
        rt_kprintf("menu: tcal fit invalid (%d), err=%d\r\n", (int)fit_status, (int)max_err);
        (void)app_cal_abort(APP_CAL_OWNER_MENU);    /* 释放会话，否则下次进 P96 只会 ERR_BUSY */
        menu_report_error(4);
        return;
    }

    grid = app_cal_grid();
    rt_kprintf("menu: tcal fit ok m=%u n=%u err=%d, saving\r\n",
               (unsigned int)model.m, (unsigned int)model.n, (int)max_err);

    for (j = 0U; (grid != RT_NULL) && (j < grid->t_count); j++)
    {
        for (i = 0U; i < grid->p_count; i++)
        {
            rt_kprintf("cal: %d,%d,%d\r\n",
                       (int)grid->p[i], (int)grid->t[j], (int)grid->raw[i][j]);
        }
    }

    save_status = app_cal_commit(APP_CAL_OWNER_MENU, &model);
    if (save_status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_enter_select(false);
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)save_status);
        menu_report_error((int)save_status);
    }
}

/**
* @brief  取消温度补偿标定，丢弃网格并回到正常运行态
* @retval 无
*/
static void menu_tcal_cancel(void)
{
    (void)app_cal_abort(APP_CAL_OWNER_MENU);
    rt_kprintf("menu: tcal cal cancelled\r\n");
    menu_enter_normal();
}

/**
* @brief  打印当前生效的标定模型（上电时一次，便于从 RTT 确认设备用的是哪一套标定）
* @retval 无
*/
static void menu_log_model(void)
{
    sensor_cal_model_t model;

    sensor_cal_model_load(param_get(), &model);
    if (!sensor_cal_model_is_valid(&model))
    {
        rt_kprintf("menu: cal model none (3pt or uncalibrated)\r\n");
        return;
    }

    if (model.n > 1U)
    {
        rt_kprintf("menu: cal model m=%u n=%u p=[%d..%d] (0.01MPa) t=[%d..%d] (0.1C)\r\n",
                   (unsigned int)model.m, (unsigned int)model.n,
                   (int)(model.p_center - model.p_half), (int)(model.p_center + model.p_half),
                   (int)(model.t_center - model.t_half), (int)(model.t_center + model.t_half));
    }
    else
    {
        rt_kprintf("menu: cal model m=%u n=%u p=[%d..%d] (0.01MPa)\r\n",
                   (unsigned int)model.m, (unsigned int)model.n,
                   (int)(model.p_center - model.p_half), (int)(model.p_center + model.p_half));
    }
}
#endif /* DPS_USING_SENSOR_FIT */

/**
* @brief  选择下一个参数（循环）
* @param  log true=打印 RTT 日志（连发时不打印）
* @retval 无
*/
static void menu_select_next(bool log)
{
    s_number = (s_number >= MENU_NUMBER_MAX) ? MENU_NUMBER_MIN : (uint8_t)(s_number + 1U);
    s_state_ticks = 0U;

    if (log)
    {
        rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_number);
    }
}

/**
* @brief  选择上一个参数（循环）
* @param  log true=打印 RTT 日志（连发时不打印）
* @retval 无
*/
static void menu_select_prev(bool log)
{
    s_number = (s_number <= MENU_NUMBER_MIN) ? MENU_NUMBER_MAX : (uint8_t)(s_number - 1U);
    s_state_ticks = 0U;

    if (log)
    {
        rt_kprintf("menu: select P%02u\r\n", (unsigned int)s_number);
    }
}

/**
* @brief  参数页调整整个参数值
* @param  direction >0=上，<0=下
* @param  step      本次步进（1/10/100/1000，按住加速）
* @retval 无
* @note   结果夹紧到 [min,max]，靠近边界时不会跨过目标值。
*/
static void menu_edit_adjust(int32_t direction, int32_t step)
{
    const menu_item_t *item = menu_current_item();
    int32_t next;

    if (item == RT_NULL)
    {
        return;
    }

    next = s_edit_value + ((direction > 0) ? step : -step);
    if (next < item->min_value)
    {
        next = item->min_value;
    }
    if (next > item->max_value)
    {
        next = item->max_value;
    }

    s_edit_value = next;
    s_state_ticks = 0U;
}

/**
* @brief  按住 UP/DOWN 时的连发步进
* @param  held_ticks 已按住的扫描节拍数（10 ms/拍）
* @retval 1/10/100/1000
* @note   0.5 s 后开始连发（步进 1）；2 s/4 s/6 s 后升为 10/100/1000，
*         4 位数参数也能在数秒内调到位。
*/
static int32_t menu_repeat_step(uint16_t held_ticks)
{
    if (held_ticks >= MENU_REPEAT_STEP3_TICKS)
    {
        return 1000;
    }
    if (held_ticks >= MENU_REPEAT_STEP2_TICKS)
    {
        return 100;
    }
    if (held_ticks >= MENU_REPEAT_STEP1_TICKS)
    {
        return 10;
    }

    return 1;
}

/**
* @brief  处理 UP/DOWN 的方向动作
* @param  direction >0=上，<0=下
* @param  step      调值步进（密码页选号时忽略）
* @param  log       true=打印选择日志
* @retval 无
* @note   连发和加速由 menu_process_keys 的按住计时负责。
*/
static void menu_handle_up_down(int32_t direction, int32_t step, bool log)
{
    s_state_ticks = 0U;

    if (s_state == MENU_STATE_SELECT)
    {
        if (direction > 0)
        {
            menu_select_next(log);
        }
        else
        {
            menu_select_prev(log);
        }
    }
    else if (s_state == MENU_STATE_EDIT)
    {
        menu_edit_adjust(direction, step);
    }
    else if (s_state == MENU_STATE_CAL_EDIT)
    {
        menu_cal_adjust(direction, step);
    }
#if DPS_USING_SENSOR_FIT
    else if (s_state == MENU_STATE_FIT_EDIT)
    {
        /* 选点数阶段忽略 step、每次 ±1；逐点阶段按 step 调压力 */
        menu_fit_adjust(direction, step);
    }
    else if (s_state == MENU_STATE_TCAL_EDIT)
    {
        menu_tcal_adjust(direction, step);
    }
#endif
    else
    {
        /* NORMAL/FEEDBACK：忽略 */
    }
}

/**
* @brief  SET 短按：正常态进密码页（报警优先）/复位报警，密码页进入参数页或动作项，
*         参数页立即保存并回密码页，标定页确认当前点并进入下一点
* @retval 无
*/
static void menu_set_short(void)
{
    const menu_item_t *item;
    const dps_param_t *param;
    int32_t *field;
    param_status_t status;

    s_state_ticks = 0U;

    if (s_state == MENU_STATE_SELECT)
    {
        item = menu_current_item();

        if (item == RT_NULL)
        {
            /* P19~P97 等未定义编号：可以选中查看，但不执行任何动作 */
            rt_kprintf("menu: P%02u undefined\r\n", (unsigned int)s_number);
        }
        else if ((item->flags & MENU_ITEM_FLAG_ZERO) != 0U)
        {
            menu_do_zero();
        }
#if DPS_USING_SENSOR_FIT
        else if ((item->flags & MENU_ITEM_FLAG_TCAL) != 0U)
        {
            menu_enter_tcal();
        }
        else if ((item->flags & MENU_ITEM_FLAG_FIT) != 0U)
        {
            menu_enter_fit();
        }
#endif
        else if ((item->flags & MENU_ITEM_FLAG_CALIBRATION) != 0U)
        {
            menu_enter_cal();
        }
        else if ((item->flags & MENU_ITEM_FLAG_ACTION) != 0U)
        {
            menu_do_save();
        }
        else
        {
            menu_enter_edit();
        }
    }
    else if (s_state == MENU_STATE_EDIT)
    {
        item = menu_current_item();
        if (item == RT_NULL)
        {
            menu_enter_normal();
            return;
        }

        field = menu_field_ptr(item);
        *field = s_edit_value;
        rt_kprintf("menu: set P%02u = %d\r\n",
                   (unsigned int)item->number, (int)s_edit_value);

        /* 参数页按确定立即落盘，成功后回密码页 */
        status = param_save();
        if (status == PARAM_OK)
        {
            rt_kprintf("menu: param save ok\r\n");
            menu_enter_select(false);
        }
        else
        {
            rt_kprintf("menu: param save failed %d\r\n", (int)status);
            menu_report_error((int)status);
        }
    }
    else if (s_state == MENU_STATE_CAL_EDIT)
    {
        /* 标定页 SET 确认当前点并进入下一点 */
        menu_cal_confirm_point();
    }
#if DPS_USING_SENSOR_FIT
    else if (s_state == MENU_STATE_FIT_EDIT)
    {
        /* P97：选点数阶段开始逐点；逐点阶段采样并进入下一点/完成 */
        menu_fit_confirm();
    }
    else if (s_state == MENU_STATE_TCAL_EDIT)
    {
        /* P96：按阶段选点数 / 启动温度点采集 / 启动压力点采集 */
        menu_tcal_confirm();
    }
#endif
    else if (s_state == MENU_STATE_NORMAL)
    {
        /* 正常态短按 SET：手动恢复模式下先复位报警；无报警（或 P7=1 自动恢复）
         * 时进入密码页。报警层对 P7=1 的手动恢复请求本来就会忽略。 */
        param = param_get();

        if (app_alarm_is_active() && (param->alarm_auto_recover == 0))
        {
            rt_kprintf("menu: alarm manual reset\r\n");
            app_alarm_confirm();
        }
        else
        {
            rt_kprintf("menu: enter\r\n");
            menu_enter_select(true);
        }
    }
    else
    {
        /* FEEDBACK：忽略 */
    }
}

/**
* @brief  SET 长按：放弃编辑 / 取消标定 / 退出密码页并返回正常运行态
* @retval 无
*/
static void menu_set_long(void)
{
    s_state_ticks = 0U;

    if (s_state == MENU_STATE_EDIT)
    {
        rt_kprintf("menu: cancel edit\r\n");
        menu_enter_normal();
    }
    else if (s_state == MENU_STATE_CAL_EDIT)
    {
        menu_cal_cancel();
    }
#if DPS_USING_SENSOR_FIT
    else if (s_state == MENU_STATE_FIT_EDIT)
    {
        menu_fit_cancel();
    }
    else if (s_state == MENU_STATE_TCAL_EDIT)
    {
        menu_tcal_cancel();
    }
#endif
    else if (s_state == MENU_STATE_SELECT)
    {
        menu_enter_normal();
    }
    else
    {
        /* NORMAL/FEEDBACK：忽略 */
    }
}

/**
* @brief  记录操作失败代码并进入提示态；提示结束后回密码页
* @param  code 失败码（取绝对值，n>9 时按 9 记录）
* @retval 无
* @note   保存成功不进入本提示态，直接回密码页。
*         无显示时失败码通过 RTT 日志 "menu: error E-n" 反馈。
*/
static void menu_report_error(int code)
{
    if (code < 0)
    {
        code = -code;
    }
    if (code > 9)
    {
        code = 9;
    }

    rt_kprintf("menu: error E-%d\r\n", code);

    s_state = MENU_STATE_FEEDBACK;
    s_feedback_ticks = MENU_FEEDBACK_TICKS;
    s_state_ticks = 0U;
}

/**
* @brief  执行保存（P8）并进入结果提示态
* @retval 无
*/
static void menu_do_save(void)
{
    param_status_t status = param_save();

    if (status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_enter_select(false);
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)status);
        menu_report_error((int)status);
    }
}

/**
* @brief  执行零点清零（P98）：采集当前压力存为 DIFF 并立即保存
* @retval 无
* @note   与量产参考工程的“密码 20/25 清零”等效：DIFF = 当前换算压力，
*         该值不减去旧零点。未标定返回 E-4，采样超时返回 E-3，保存失败沿用 E-1/E-2。
*/
static void menu_do_zero(void)
{
    dps_param_t *param = param_get();
    int32_t raw;
    int32_t pressure;
    param_status_t status;

    if (!sensor_calibration_valid(param))
    {
        rt_kprintf("menu: zero failed, not calibrated\r\n");
        menu_report_error(4);
        return;
    }

    if (sensor_get_last_raw(&raw) != SENSOR_OK)
    {
        rt_kprintf("menu: zero failed, no sample\r\n");
        menu_report_error(3);
        return;
    }

    /* 未减旧零点的当前压力（参考工程 DIFF = CalPressur(AD)） */
    pressure = sensor_raw_to_pressure(raw, param, RT_NULL, RT_NULL);
    param->zero_offset = pressure;
    rt_kprintf("menu: zero offset=%d\r\n", (int)pressure);

    status = param_save();
    if (status == PARAM_OK)
    {
        menu_enter_select(false);
    }
    else
    {
        rt_kprintf("menu: zero save failed %d\r\n", (int)status);
        menu_report_error((int)status);
    }
}

/**
* @brief  处理三个按键：UP/DOWN 按下沿 + 连发加速，SET 短按/长按区分
* @retval 无
* @note   SET 按下沿不动作，释放时按按住时长决定短按；达到 1 s 先执行长按，
*         释放时不再重复触发短按。UP/DOWN 按住 0.5 s 后连发，
*         2 s/4 s/6 s 后步进自动升为 10/100/1000。
*/
static void menu_process_keys(void)
{
    bool set_pressed = bsp_key_pressed_event(APP_MENU_KEY_SET);
    bool up_pressed = bsp_key_pressed_event(APP_MENU_KEY_UP);
    bool down_pressed = bsp_key_pressed_event(APP_MENU_KEY_DOWN);

    /* 提示态：消费掉所有按键事件，避免恢复后执行排队动作 */
    if (s_state == MENU_STATE_FEEDBACK)
    {
        s_set_wait_release = false;
        s_set_handled = false;
        s_set_ticks = 0U;
        s_up_held = false;
        s_down_held = false;
        s_up_ticks = 0U;
        s_down_ticks = 0U;
        return;
    }

    /* UP/DOWN：按下沿先动作一次（步进 1） */
    if (up_pressed)
    {
        s_up_held = true;
        s_up_ticks = 0U;
        menu_handle_up_down(1, 1, true);
    }

    if (down_pressed)
    {
        s_down_held = true;
        s_down_ticks = 0U;
        menu_handle_up_down(-1, 1, true);
    }

    /* UP/DOWN：按住连发，按按住时长自动加速 */
    if (s_up_held)
    {
        if (!bsp_key_is_down(APP_MENU_KEY_UP))
        {
            s_up_held = false;
        }
        else
        {
            s_up_ticks++;
            if ((s_up_ticks >= MENU_REPEAT_DELAY_TICKS) &&
                (((s_up_ticks - MENU_REPEAT_DELAY_TICKS) % MENU_REPEAT_PERIOD_TICKS) == 0U))
            {
                menu_handle_up_down(1, menu_repeat_step(s_up_ticks), false);
            }
        }
    }

    if (s_down_held)
    {
        if (!bsp_key_is_down(APP_MENU_KEY_DOWN))
        {
            s_down_held = false;
        }
        else
        {
            s_down_ticks++;
            if ((s_down_ticks >= MENU_REPEAT_DELAY_TICKS) &&
                (((s_down_ticks - MENU_REPEAT_DELAY_TICKS) % MENU_REPEAT_PERIOD_TICKS) == 0U))
            {
                menu_handle_up_down(-1, menu_repeat_step(s_down_ticks), false);
            }
        }
    }

    /* SET：按下沿只记录，释放时区分短按；按住 1s 触发长按 */
    if (set_pressed)
    {
        s_set_wait_release = true;
        s_set_handled = false;
        s_set_ticks = 0U;
    }

    if (s_set_wait_release)
    {
        if (bsp_key_is_down(APP_MENU_KEY_SET))
        {
            if (!s_set_handled)
            {
                s_set_ticks++;
                if (s_set_ticks >= MENU_LONG_PRESS_TICKS)
                {
                    s_set_handled = true;
                    menu_set_long();
                }
            }
        }
        else
        {
            if (!s_set_handled)
            {
                menu_set_short();
            }

            s_set_wait_release = false;
            s_set_handled = false;
            s_set_ticks = 0U;
        }
    }
}

/**
* @brief  状态计时：菜单超时与操作结果提示
* @retval 无
* @note   标定页（CAL_EDIT/FIT_EDIT/TCAL_EDIT）不参与 30 s 超时；
*         TCAL_EDIT 的等待阶段由 menu_tcal_poll() 按节拍推进。
*/
static void menu_update_state(void)
{
    if ((s_state == MENU_STATE_SELECT) || (s_state == MENU_STATE_EDIT))
    {
        s_state_ticks++;
        if (s_state_ticks >= MENU_IDLE_TIMEOUT_TICKS)
        {
            rt_kprintf("menu: timeout\r\n");
            menu_enter_normal();
            return;
        }
    }

    if (s_state == MENU_STATE_FEEDBACK)
    {
        if (s_feedback_ticks > 0U)
        {
            s_feedback_ticks--;
            if (s_feedback_ticks == 0U)
            {
                /* 所有参数/动作/标定结果提示结束后都回密码页 */
                menu_enter_select(false);
            }
        }
    }
    else
    {
        /* NORMAL/SELECT/EDIT/CAL_EDIT/FIT_EDIT：只靠按键事件推进 */
#if DPS_USING_SENSOR_FIT
        if (s_state == MENU_STATE_TCAL_EDIT)
        {
            menu_tcal_poll();                       /* 推进等待中的温度/原始码采集 */
        }
#endif
    }
}

#if DPS_USING_SENSOR_FIT
/**
* @brief  用已存三点标定数据生成单温度曲面模型（上电迁移）
* @retval 无
* @note   仅在模型无效、三点数据有效时执行；成功写 RAM 并 param_save()。
*         不修改 cal_raw[]/cal_pressure[]；P97 的手动标定可随时覆盖本模型。
*         只接受经过三点的单调二次曲线；二次非单调（三点数据曲率/一致性差）时
*         不迁移，继续用三点分段线性 —— 退化为直线会让被舍弃的标定点读数偏移。
*         三点数据与 P98 零点是配套标定的，迁移时保留原零点，避免上电后读数跳变。
*/
static void menu_derive_model_from_three_point(void)
{
    dps_param_t *param = param_get();
    sensor_cal_model_t current;
    sensor_cal_model_t model;
    sensor_cal_status_t fit_status;
    param_status_t save_status;
    int32_t err = 0;

    sensor_cal_model_load(param, &current);
    if (sensor_cal_model_is_valid(&current))
    {
        return;                             /* 已有模型（P97 或上次迁移），不覆盖 */
    }

    if (!sensor_calibration_valid_arrays(param->cal_raw, param->cal_pressure))
    {
        return;                             /* 没有可用的三点数据 */
    }

    fit_status = sensor_cal_fit_three_point(param->cal_pressure, param->cal_raw, &model, &err);
    if (fit_status != SENSOR_CAL_OK)
    {
        if (fit_status == SENSOR_CAL_ERR_ACCURACY)
        {
            rt_kprintf("menu: 3pt quadratic not monotonic, keep 3pt\r\n");
        }
        else
        {
            rt_kprintf("menu: 3pt->fit failed (%d), err=%d\r\n", (int)fit_status, (int)err);
        }
        return;                             /* 模型保持无效，运行期继续走三点分段线性 */
    }

    sensor_cal_model_store(param, &model);
    /* 保留 P98 零点：三点标定与零点是配套的，清掉会让读数跳变 */
    save_status = param_save();

    rt_kprintf("menu: 3pt->fit m=%u err=%d %s\r\n",
               (unsigned int)model.m, (int)err,
               (save_status == PARAM_OK) ? "saved" : "ram only");
}
#endif /* DPS_USING_SENSOR_FIT */

/**
* @brief  菜单线程入口：10 ms 扫描按键并推进状态机
* @param  parameter 未使用
* @retval 无
*/
static void menu_thread_entry(void *parameter)
{
    (void)parameter;

#if DPS_USING_SENSOR_FIT
    /* 上电迁移一次：模型无效时用已存三点数据生成拟合模型，避免现场手动逐点标定 */
    menu_derive_model_from_three_point();
    menu_log_model();
#endif

    for (;;)
    {
        bsp_key_scan();
        menu_process_keys();
        menu_update_state();
        rt_thread_mdelay(MENU_SCAN_PERIOD_MS);
    }
}

/**
* @brief  初始化并启动参数菜单线程
* @retval RT_EOK 成功；其他值为 rt_thread_init 失败码
*/
rt_err_t app_menu_init(void)
{
    rt_err_t result;

    s_state = MENU_STATE_NORMAL;
    s_number = MENU_NUMBER_MIN;
    s_edit_value = 0;
    s_state_ticks = 0U;
    s_feedback_ticks = 0U;
    s_cal_index = 0U;
#if DPS_USING_SENSOR_FIT
    s_fit_phase = MENU_FIT_COUNT;
    s_fit_count = APP_MENU_FIT_POINTS_DEFAULT;
    s_fit_index = 0U;
    s_tcal_phase = MENU_TCAL_COUNT_M;
    s_tcal_ti = 0U;
    s_tcal_pi = 0U;
#endif
    s_set_wait_release = false;
    s_set_handled = false;
    s_set_ticks = 0U;
    s_up_held = false;
    s_down_held = false;
    s_up_ticks = 0U;
    s_down_ticks = 0U;

    result = rt_thread_init(&s_menu_thread, "menu",
                            menu_thread_entry, RT_NULL,
                            s_menu_stack, sizeof(s_menu_stack),
                            MENU_THREAD_PRIORITY, MENU_THREAD_TIMESLICE);
    if (result == RT_EOK)
    {
        rt_thread_startup(&s_menu_thread);
        rt_kprintf("menu: thread started\r\n");
    }

    return result;
}
