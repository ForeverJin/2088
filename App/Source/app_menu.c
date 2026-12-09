/************************************************************************************************/
/**
* @file               app_menu.c
* @author             2088 Project
* @brief              参数设置菜单实现（3 键：SET/UP/DOWN，按键消抖/短长按/连发加速）。
*                     参数编号沿用说明书：P1（压力单位）、P2（小数位）、P3（手动补偿）、P9～P15、P17
*                     （P4～P7、P16、P18 已删除）。
*                     菜单状态与操作结果经页面模型（app_menu_view.c → display_screen_show()）
*                     显示到当前编译选择的屏（rtconfig.h 的 DPS_DISPLAY_PANEL），菜单逻辑
*                     不随屏变化；同时保留 RTT 日志（前缀 menu:）便于调试。
*
**************************************************************************************************
* @attention
* 交互状态机（密码页 + 参数设置页 + 标定页），按键为 SET/UP/DOWN 三个：
*   NORMAL   --短按SET--> SELECT(密码页, P01)
*   SELECT   --UP/DOWN--> 选择 P01…P99（连续编号；未定义的编号可选中但不执行动作）
*   SELECT   --短按SET--> EDIT（参数页）/ P8 保存 / P98 零点 /
*                         P97 拟合标定 / P96 温度补偿标定
*   SELECT   --长按SET 或 30s 超时--> NORMAL
*   EDIT     --UP/DOWN--> 直接调值（短按 ±1，按住 0.5 s 后连发并加速，越界夹紧）
*   EDIT     --短按SET--> 写回参数并立即 param_save()，成功后显示 SAVED 800 ms 再回 SELECT；
*                         失败提示 E-n 后回 SELECT
*   EDIT     --长按SET 或 30s 超时--> NORMAL
*   FEEDBACK --800ms--> SELECT（保存成功 SAVED / P8/P98/P97/P96 结果）
*
*   不再按位编辑：UP/DOWN 每次调整整个值。按住 0.5 s 后每 100 ms 连发；
*   按住 2 s/4 s/6 s 后步进自动升为 10/100/1000。
*
*   短按 SET 在释放时判定；长按 SET 在按住满 1 s 时立即执行，释放后不再补短按。
*   正常态短按 SET 始终进入密码页。
*
*   压力换算只走 sensor_cal 的曲面模型（DPS_USING_SENSOR_FIT 固定为 1）；
*   标定入口为 P97 多点拟合（FIT_EDIT）与 P96 温度补偿（TCAL_EDIT），两者共用模型字段，
*   后做的标定覆盖先做的。三点标定（P99）与三点分段线性换算已删除。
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
*     SELECT(P96) --短按SET--> TCAL_EDIT(TCAL_COUNT_M)；温度无效时不进入（E-3）
*     UP/DOWN 选压力点数 M（3~8），SET；UP/DOWN 选温度点数 N（2~7），SET 开启会话；
*     每个温度点：恒温后按 SET，非阻塞等待 GX1832 温度稳定（10 个新样本极差 ≤ 1.0 ℃），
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
#include <string.h>
#include "app_menu.h"
#include "param.h"
#include "sensor.h"
#include "app_measure.h"
#include "app_cal.h"
#include "app_log.h"
#include "app_menu_view.h"

/*-------------------------------------------defines--------------------------------------------*/
#if DPS_USING_SENSOR_FIT
#define MENU_THREAD_STACK_SIZE          (768)       /* 栈预算 = callgraph 最深调用链 + 64 B（中断栈帧 32 B +
                                                    * PendSV 保存 r4-r11 的 32 B）+ 余量。最深链是 P96 收尾：
                                                    * menu_tcal_finish → app_cal_fit → sensor_cal_fit_auto */
#else
#define MENU_THREAD_STACK_SIZE          (512)       /* FIT=0：原按键/标定链 252 B；新增
                                                    * app_menu_view → display_screen_show 的
                                                    * 绘制链后留 200 B 余量 */
#endif
#define MENU_THREAD_PRIORITY            (3)         /* 低于 main(2，内核按 RT_THREAD_PRIORITY_MAX/3 计算)，
                                                     * 高于 measure(4) */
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
#define MENU_ITEM_FLAG_ZERO             (0x04U)     /* P98：零点清零，不进入编辑 */
#define MENU_ITEM_FLAG_FIT              (0x08U)     /* P97：多点拟合标定入口（仅 FIT=1） */
#define MENU_ITEM_FLAG_TCAL             (0x10U)     /* P96：温度补偿标定入口（仅 FIT=1） */
#define MENU_ITEM_OFFSET_NONE           (0xFFFFU)

/* 密码页可选编号范围：P1~P99 连续，UP/DOWN 逐个递增/递减。
 * 表内未定义的编号（P4~P7、P16、P18 及 P19~P97）只参与选择，SET 不执行任何动作。 */
#define MENU_NUMBER_MIN                 (1U)
#define MENU_NUMBER_MAX                 (99U)

/* 标定页暂时固定按 MPa 显示/输入（0.01 MPa 整数），参数与内部计算是 kPa，
 * 在标定页 ↔ 参数之间按 ×10 / ÷10 换算。 */
#define MENU_CAL_PRESSURE_MAX_MPA       (SENSOR_PRESSURE_MAX / 10)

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
*         后续确认后只改本表。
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
    MENU_STATE_NORMAL = 0,                          /**< 正常运行态（显示正常测量页） */
    MENU_STATE_SELECT,                              /**< 密码页：选择参数号 */
    MENU_STATE_EDIT,                                /**< 参数设置页：按位编辑 */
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

#define MENU_ZERO_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_ZERO }

#define MENU_FIT_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_FIT }

#define MENU_TCAL_ITEM(p) \
    { (uint8_t)(p), MENU_ITEM_OFFSET_NONE, 0, 0, 0U, MENU_ITEM_FLAG_TCAL }

/* P1、P2、P3、P9~P17 有定义的项（P4~P7、P16、P18 已删除）；
 * P8 为保存命令；P98 为零点清零；P96/P97 为标定入口（说明书之外的工程约定） */
/* 密码页按编号 P1~P99 连续选择，本表只列有定义的项；其余编号由 menu_current_item() 返回 NULL。 */
static const menu_item_t s_menu_items[] =
{
    MENU_ITEM(1U,  pressure_unit,           0, (PARAM_UNIT_COUNT - 1U), 0U), /* 压力单位 0=MPa 1=kPa 2=mmH2O 3=psi */
    MENU_ITEM(2U,  decimal_point,           PARAM_DECIMAL_MIN, PARAM_DECIMAL_MAX, 0U), /* 面板小数位 0~2 */
    MENU_ITEM(3U,  zero_offset,             -99999, 99999, 0U), /* 手动零点补偿；显示单位/小数位按 P1/P2 动态计算 */
    MENU_ACTION_ITEM(8U),                                       /* 保存全部参数 */
    MENU_ITEM(9U,  display_mode,            0, 1,    0U),   /* 0=压力 1=重量 */
    MENU_ITEM(10U, cylinder_diameter_mm,    0, 999,  0U),   /* mm */
    MENU_ITEM(11U, cylinder_count,          0, 99,   0U),   /* 支 */
    MENU_ITEM(12U, elevator_accel_ratio,    0, 2000, 0U),   /* 千分比倍率，1000=1.0 */
    MENU_ITEM(13U, platform_weight,         0, 9999, 0U),   /* 平台自重 kg */
    MENU_ITEM(14U, reserved_p14,            0, 9999, 0U),   /* 485 从站地址（1~247；0/越界按 1 处理） */
    MENU_ITEM(15U, reserved_p15,            0, 9999, 0U),   /* 485 波特率档（0=9600 1=19200 2=38400 3=115200；越界按 0） */
    MENU_ITEM(17U, filter_time,             0, 999,  0U),   /* ×20 ms */
    MENU_ZERO_ITEM(98U),                                        /* 零点清零：采集当前压力存为 DIFF */
    MENU_TCAL_ITEM(96U),                                        /* 温度补偿标定：M×N 网格，经 app_cal 接口 */
    MENU_FIT_ITEM(97U),                                         /* 多点拟合标定：选 M + 逐点采样 */
};

#define MENU_ITEM_COUNT ((uint8_t)(sizeof(s_menu_items) / sizeof(s_menu_items[0])))

static struct rt_thread s_menu_thread;
static rt_uint8_t       s_menu_stack[MENU_THREAD_STACK_SIZE];

static menu_state_t     s_state = MENU_STATE_NORMAL;
static uint8_t          s_number = MENU_NUMBER_MIN; /* 密码页当前选中的参数号 1~99 */
static int32_t          s_edit_value = 0;
static uint16_t         s_state_ticks = 0U;
static uint16_t         s_feedback_ticks = 0U;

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
static int16_t          s_fit_p[APP_MENU_FIT_POINTS_MAX];      /* 标定页输入，0.01 MPa（≤9999） */
static int32_t          s_fit_p_kpa[APP_MENU_FIT_POINTS_MAX];  /* 交给 sensor_cal 的内部单位，kPa */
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

/* 显示视图：操作结果提示内容 + 标定等待标志 + 刷新节拍 */
static bool             s_feedback_ok = false;
static int8_t           s_feedback_code = 0;
static const char      *s_feedback_detail = RT_NULL;
#if DPS_USING_SENSOR_FIT
static bool             s_view_waiting = false;     /* 仅 P96/P97 的等待视图使用 */
#endif
static rt_tick_t        s_view_last_tick = 0U;

/*-------------------------------------------functions------------------------------------------*/
static int32_t *menu_field_ptr(const menu_item_t *item);
static void menu_enter_normal(void);
static void menu_enter_select(bool reset_index);
static void menu_enter_edit(void);
static void menu_edit_adjust(int32_t direction, int32_t step);
static void menu_adjust_cal_pressure(int32_t direction, int32_t step);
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
static void menu_report_error(int code, const char *detail);
static void menu_report_saved(void);
static void menu_view_refresh(void);
static void menu_view_tick(void);
static void menu_view_build(app_menu_view_info_t *info);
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
* @brief  P3 手动补偿的显示上限（按 P1 单位、P2 小数位换算）
* @retval int32_t 正向上限；负向取同样的绝对值
* @note   上限来自 SENSOR_PRESSURE_MAX，经面板主值 5 位钳位，所以 mmH2O / 多位小数时会小于满量程。
*/
static int32_t menu_comp_display_limit(void)
{
    const dps_param_t *param = param_get();
    int32_t limit;

    limit = app_measure_pressure_to_display(SENSOR_PRESSURE_MAX, param->pressure_unit,
                                            param->decimal_point, RT_NULL);

    return (limit < 0) ? -limit : limit;
}

/**
* @brief  P3 当前值（kPa）按 P1/P2 换算成显示整数
* @param  out_decimals 输出：实际小数位（可为 RT_NULL）
* @retval int32_t 显示整数，已按面板主值 5 位钳位（±99999）
* @note   编辑页与菜单页共用，保证选号页看到的数和编辑页初值一致。
*/
static int32_t menu_comp_display_value(uint8_t *out_decimals)
{
    const dps_param_t *param = param_get();
    int32_t limit = menu_comp_display_limit();
    int32_t value;

    value = app_measure_pressure_to_display(param->zero_offset, param->pressure_unit,
                                            param->decimal_point, out_decimals);

    if (value < -limit)
    {
        value = -limit;
    }
    if (value > limit)
    {
        value = limit;
    }

    return value;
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
*         P3（zero_offset）内部存 kPa，按 P1 单位、P2 小数位换算成显示值后编辑，
*         保存时再换回 kPa。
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

    if (item->number == 3U)
    {
        s_edit_value = menu_comp_display_value(RT_NULL);
    }
    else
    {
        s_edit_value = *field;
        if (s_edit_value < item->min_value)
        {
            s_edit_value = item->min_value;
        }
        if (s_edit_value > item->max_value)
        {
            s_edit_value = item->max_value;
        }
    }

    s_state = MENU_STATE_EDIT;
    s_state_ticks = 0U;

    rt_kprintf("menu: edit P%02u value=%d\r\n",
               (unsigned int)item->number, (int)s_edit_value);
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
        menu_adjust_cal_pressure(direction, step);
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
    bool ok;

    /* 阻塞等待期间菜单线程不再扫描按键，先把 "SAMPLING..." 画到屏上 */
    s_view_waiting = true;
    menu_view_refresh();

    ok = (app_cal_acquire_wait(APP_CAL_SRC_RAW, MENU_FIT_SAMPLE_TIMEOUT_MS, raw) == APP_CAL_OK);

    s_view_waiting = false;
    return ok;
}

/**
* @brief  拟合标定 SET：选点数阶段开始逐点；逐点阶段采样并进入下一点/完成
* @retval 无
* @note   采样只读 sensor_get_last_raw_with_tick()，不访问 JHM1400F 总线；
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
*         RAM 中的新模型本次运行仍有效（与 P96 的落盘失败行为一致）。
*/
static void menu_fit_finish(void)
{
    sensor_cal_model_t model;
    sensor_cal_status_t fit_status;
    int32_t max_err = -1;
    param_status_t save_status;
    dps_param_t *param = param_get();
    uint8_t i;

    /* 标定页输入是 0.01 MPa，sensor_cal/参数使用 kPa */
    for (i = 0U; i < s_fit_count; i++)
    {
        s_fit_p_kpa[i] = s_fit_p[i] * 10;
    }

    fit_status = sensor_cal_fit_single(s_fit_p_kpa, s_fit_raw, s_fit_count, &model, &max_err);
    if (fit_status != SENSOR_CAL_OK)
    {
        rt_kprintf("menu: fit invalid (%d), err=%d\r\n", (int)fit_status, (int)max_err);
        menu_report_error(4, "FIT FAIL");
        return;
    }

    rt_kprintf("menu: fit ok m=%u err=%d, saving\r\n",
               (unsigned int)model.m, (int)max_err);

    sensor_cal_model_store(param, &model);
    param->zero_offset = 0;                 /* 新拟合生效后旧零点清零（与 P96 一致） */

    save_status = param_save();
    if (save_status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_report_saved();
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)save_status);
        menu_report_error((int)save_status, "SAVE FAIL");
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
* @note   温度点取自 GX1832，温度源无效时不进入（E-3）。
*/
static void menu_enter_tcal(void)
{
    int32_t t_01c;

    if (!sensor_get_temperature(&t_01c))
    {
        rt_kprintf("menu: tcal unavailable, no temperature\r\n");
        menu_report_error(3, "NO TEMP");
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
        s_edit_value = (grid != RT_NULL) ? (grid->p[pi] / 10) : 0;  /* 内部 kPa → 标定页 0.01 MPa */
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
        menu_adjust_cal_pressure(direction, step);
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
            menu_report_error(3, "CAL BUSY");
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
        (void)app_cal_set_pressure(APP_CAL_OWNER_MENU, s_tcal_pi, s_edit_value * 10);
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
        menu_report_error(4, "FIT FAIL");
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
                       (int)(grid->p[i] / 10), (int)grid->t[j], (int)grid->raw[i][j]);
        }
    }

    save_status = app_cal_commit(APP_CAL_OWNER_MENU, &model);
    if (save_status == PARAM_OK)
    {
        rt_kprintf("menu: param save ok\r\n");
        menu_report_saved();
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)save_status);
        menu_report_error((int)save_status, "SAVE FAIL");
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
    int32_t p_lo;
    int32_t p_hi;

    sensor_cal_model_load(param_get(), &model);
    if (!sensor_cal_model_is_valid(&model))
    {
        rt_kprintf("menu: cal model none (3pt or uncalibrated)\r\n");
        return;
    }

    /* 模型里压力是 kPa；日志按 0.01 MPa 打印，便于和标定页对照 */
    p_lo = (model.p_center - model.p_half) / 10;
    p_hi = (model.p_center + model.p_half) / 10;

    if (model.n > 1U)
    {
        rt_kprintf("menu: cal model m=%u n=%u p=[%d.%02d..%d.%02d] MPa t=[%d..%d] 0.1C\r\n",
                   (unsigned int)model.m, (unsigned int)model.n,
                   (int)(p_lo / 100), (int)(p_lo % 100), (int)(p_hi / 100), (int)(p_hi % 100),
                   (int)(model.t_center - model.t_half), (int)(model.t_center + model.t_half));
    }
    else
    {
        rt_kprintf("menu: cal model m=%u n=%u p=[%d.%02d..%d.%02d] MPa\r\n",
                   (unsigned int)model.m, (unsigned int)model.n,
                   (int)(p_lo / 100), (int)(p_lo % 100), (int)(p_hi / 100), (int)(p_hi % 100));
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
* @brief  标定页调整当前压力：±step 后夹到 [0, MENU_CAL_PRESSURE_MAX_MPA]（0.01 MPa）
* @param  direction >0=上，<0=下
* @param  step      本次步进（1/10/100/1000，按住加速）
* @retval 无
* @note   P97/P96 的逐点编辑共用；P99 已删除。
*/
static void menu_adjust_cal_pressure(int32_t direction, int32_t step)
{
    int32_t next = s_edit_value + ((direction > 0) ? step : -step);

    if (next < 0)
    {
        next = 0;
    }
    if (next > MENU_CAL_PRESSURE_MAX_MPA)
    {
        next = MENU_CAL_PRESSURE_MAX_MPA;
    }

    s_edit_value = next;
    s_state_ticks = 0U;
}

/**
* @brief  参数页调整整个参数值
* @param  direction >0=上，<0=下
* @param  step      本次步进（1/10/100/1000，按住加速）
* @retval 无
* @note   结果夹紧到 [min,max]，靠近边界时不会跨过目标值。
*         P3 的编辑值是 P1/P2 换算后的显示值，上限随单位/小数位变化（±menu_comp_display_limit）。
*/
static void menu_edit_adjust(int32_t direction, int32_t step)
{
    const menu_item_t *item = menu_current_item();
    int32_t next;
    int32_t min_value;
    int32_t max_value;

    if (item == RT_NULL)
    {
        return;
    }

    if (item->number == 3U)
    {
        int32_t limit = menu_comp_display_limit();

        min_value = -limit;
        max_value = limit;
    }
    else
    {
        min_value = item->min_value;
        max_value = item->max_value;
    }

    next = s_edit_value + ((direction > 0) ? step : -step);
    if (next < min_value)
    {
        next = min_value;
    }
    if (next > max_value)
    {
        next = max_value;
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
* @brief  SET 短按：正常态进密码页，密码页进入参数页或动作项，
*         参数页保存后显示结果提示再回密码页，标定页确认当前点并进入下一点
* @retval 无
*/
static void menu_set_short(void)
{
    const menu_item_t *item;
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

        if (item->number == 3U)
        {
            /* P3：编辑值按 P1/P2 显示，写回前换回内部 kPa */
            const dps_param_t *param = param_get();

            *field = app_measure_display_to_pressure(s_edit_value, param->pressure_unit,
                                                     param->decimal_point);
            rt_kprintf("menu: set P%02u = %d (%d kPa)\r\n",
                       (unsigned int)item->number, (int)s_edit_value, (int)*field);
        }
        else
        {
            *field = s_edit_value;
            rt_kprintf("menu: set P%02u = %d\r\n",
                       (unsigned int)item->number, (int)s_edit_value);
        }

        /* 参数页按确定立即落盘，保存成功/失败都先显示 800 ms 提示 */
        status = param_save();
        if (status == PARAM_OK)
        {
            rt_kprintf("menu: param save ok\r\n");
            menu_report_saved();
        }
        else
        {
            rt_kprintf("menu: param save failed %d\r\n", (int)status);
            menu_report_error((int)status, "SAVE FAIL");
        }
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
        /* 正常态短按 SET：进入密码页 */
        rt_kprintf("menu: enter\r\n");
        menu_enter_select(true);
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
* @param  code   失败码（取绝对值，n>9 时按 9 记录）
* @param  detail 失败原因短文本（显示在提示框第二行，可为 RT_NULL）
* @retval 无
* @note   保存成功由 menu_report_saved() 进入 SAVED 提示态；失败进入本提示态。
*         失败码同时打印到 RTT 日志 "menu: error E-n"。
*/
static void menu_report_error(int code, const char *detail)
{
    if (code < 0)
    {
        code = -code;
    }
    if (code > 9)
    {
        code = 9;
    }

    rt_kprintf("menu: error E-%d %s\r\n", code, (detail != RT_NULL) ? detail : "");

    s_feedback_ok = false;
    s_feedback_code = (int8_t)code;
    s_feedback_detail = detail;
#if DPS_USING_SENSOR_FIT
    s_view_waiting = false;
#endif
    s_state = MENU_STATE_FEEDBACK;
    s_feedback_ticks = MENU_FEEDBACK_TICKS;
    s_state_ticks = 0U;
}

/**
* @brief  操作成功提示（显示 "SAVED"），800 ms 后回密码页
* @retval 无
*/
static void menu_report_saved(void)
{
    s_feedback_ok = true;
    s_feedback_code = 0;
    s_feedback_detail = RT_NULL;
#if DPS_USING_SENSOR_FIT
    s_view_waiting = false;
#endif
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
        menu_report_saved();
    }
    else
    {
        rt_kprintf("menu: param save failed %d\r\n", (int)status);
        menu_report_error((int)status, "SAVE FAIL");
    }
}

/**
* @brief  执行零点清零（P98）：采集当前压力存为 DIFF 并立即保存
* @retval 无
* @note   与量产参考工程的“密码 20/25 清零”等效：DIFF = 当前换算压力，
*         该值不减去旧零点。未标定返回 E-4，采样超时返回 E-3，保存失败沿用 E-1/E-2。
*         P3 是手动补偿参数，直接编辑同一个 zero_offset 字段。
*/
static void menu_do_zero(void)
{
    dps_param_t *param = param_get();
    int32_t pressure;
    param_status_t status;

    if (!sensor_calibration_valid(param))
    {
        rt_kprintf("menu: zero failed, not calibrated\r\n");
        menu_report_error(4, "NOT CAL");
        return;
    }

    if (sensor_get_last_pressure(&pressure) != SENSOR_OK)
    {
        rt_kprintf("menu: zero failed, no sample\r\n");
        menu_report_error(3, "NO SAMPLE");
        return;
    }

    param->zero_offset = pressure;
    rt_kprintf("menu: zero offset=%d\r\n", (int)pressure);

    status = param_save();
    if (status == PARAM_OK)
    {
        menu_report_saved();
    }
    else
    {
        rt_kprintf("menu: zero save failed %d\r\n", (int)status);
        menu_report_error((int)status, "SAVE FAIL");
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

/*------------------------------------------显示视图-------------------------------------------*/
/**
* @brief  参数编号对应的显示名称
* @param  number P 编号
* @retval 名称；未定义编号返回 RT_NULL
*/
static const char *menu_item_name(uint8_t number)
{
    switch (number)
    {
    case 1U:   return "PRESSURE UNIT";
    case 2U:   return "DECIMAL POINT";
    case 3U:   return "MANUAL COMP";
    case 8U:   return "SAVE ALL";
    case 9U:   return "DISPLAY MODE";
    case 10U:  return "CYL DIAMETER";
    case 11U:  return "CYL COUNT";
    case 12U:  return "ACCEL RATIO";
    case 13U:  return "PLATFORM WT";
    case 14U:  return "RESERVED 14";
    case 15U:  return "RESERVED 15";
    case 17U:  return "FILTER TIME";
    case 96U:  return "TEMP COMP";
    case 97U:  return "MULTI POINT";
    case 98U:  return "ZERO SET";
    case 99U:  return "3 POINT CAL";
    default:   return RT_NULL;
    }
}

/**
* @brief  填充选号页信息（也作为提示态的背景页）
* @param  info 输出
* @retval 无
*/
static void menu_view_fill_select(app_menu_view_info_t *info)
{
    const menu_item_t *item = menu_current_item();

    info->view = APP_MENU_VIEW_SELECT;
    info->number = s_number;
    info->name = RT_NULL;
    info->value = 0;
    info->min_value = 0;
    info->max_value = 0;
    info->decimals = 0U;
    info->unit = DISPLAY_UNIT_NONE;
    info->action_item = false;
    info->enum_item = false;
    info->value_valid = true;

    if (item == RT_NULL)
    {
        /* 未定义编号：可以选中查看，但 SET 不执行动作 */
        return;
    }

    info->name = menu_item_name(s_number);
    info->min_value = item->min_value;
    info->max_value = item->max_value;
    info->decimals = item->decimals;
    info->action_item = ((item->flags & (MENU_ITEM_FLAG_ACTION | MENU_ITEM_FLAG_ZERO |
                                          MENU_ITEM_FLAG_FIT | MENU_ITEM_FLAG_TCAL)) != 0U);
    info->enum_item = (s_number == 9U);

    if ((!info->action_item) && (item->flags == 0U))
    {
        if (s_number == 3U)
        {
            /* P3 存 kPa，选号页/编辑页都按 P1 单位、P2 小数位显示 */
            const dps_param_t *param = param_get();
            uint8_t decimals = 0U;
            int32_t limit = menu_comp_display_limit();

            info->value = menu_comp_display_value(&decimals);
            info->decimals = decimals;
            info->unit = app_menu_view_unit_from_code(param->pressure_unit);
            info->min_value = -limit;
            info->max_value = limit;
        }
        else
        {
            info->value = *menu_field_ptr(item);
        }
    }
}

/**
* @brief  把当前菜单状态翻译成视图信息
* @param  info 输出
* @retval 无
*/
static void menu_view_build(app_menu_view_info_t *info)
{
    memset(info, 0, sizeof(*info));
    info->value_valid = true;

    switch (s_state)
    {
    case MENU_STATE_NORMAL:
        info->view = APP_MENU_VIEW_NORMAL;
        break;

    case MENU_STATE_SELECT:
        menu_view_fill_select(info);
        break;

    case MENU_STATE_EDIT:
        menu_view_fill_select(info);
        info->view = APP_MENU_VIEW_EDIT;
        info->value = s_edit_value;         /* 编辑中的值，尚未写回参数 */
        break;

#if DPS_USING_SENSOR_FIT
    case MENU_STATE_FIT_EDIT:
        if (s_fit_phase == MENU_FIT_COUNT)
        {
            info->view = APP_MENU_VIEW_COUNT;
            info->number = 97U;
            info->name = "PRESSURE POINTS";
            info->value = (int32_t)s_fit_count;
            info->min_value = (int32_t)APP_MENU_FIT_POINTS_MIN;
            info->max_value = (int32_t)APP_MENU_FIT_POINTS_MAX;
        }
        else
        {
            info->view = APP_MENU_VIEW_FIT_POINT;
            info->number = 97U;
            info->name = menu_item_name(97U);
            info->value = s_edit_value;
            info->decimals = 2U;
            info->unit = DISPLAY_UNIT_MPA;
            info->index = (uint8_t)(s_fit_index + 1U);
            info->total = s_fit_count;
            info->waiting = s_view_waiting;
        }
        break;

    case MENU_STATE_TCAL_EDIT:
        switch (s_tcal_phase)
        {
        case MENU_TCAL_COUNT_M:
            info->view = APP_MENU_VIEW_COUNT;
            info->number = 96U;
            info->name = "PRESSURE POINTS";
            info->value = (int32_t)s_tcal_m;
            info->min_value = (int32_t)APP_MENU_FIT_POINTS_MIN;
            info->max_value = (int32_t)APP_MENU_FIT_POINTS_MAX;
            break;

        case MENU_TCAL_COUNT_N:
            info->view = APP_MENU_VIEW_COUNT;
            info->number = 96U;
            info->name = "TEMPERATURE POINTS";
            info->value = (int32_t)s_tcal_n;
            info->min_value = (int32_t)APP_MENU_TCAL_N_MIN;
            info->max_value = (int32_t)APP_MENU_TCAL_N_MAX;
            break;

        case MENU_TCAL_TEMP:
        case MENU_TCAL_TEMP_WAIT:
        {
            int32_t t_01c = 0;
            bool temp_valid = sensor_get_temperature(&t_01c);

            info->view = APP_MENU_VIEW_TCAL_TEMP;
            info->number = 96U;
            info->name = "STABILIZE TEMP";
            info->value = temp_valid ? t_01c : 0;
            info->value_valid = temp_valid;
            info->decimals = 1U;
            info->unit = DISPLAY_UNIT_C;
            info->index = (uint8_t)(s_tcal_ti + 1U);
            info->total = s_tcal_n;
            info->waiting = (s_tcal_phase == MENU_TCAL_TEMP_WAIT);
            break;
        }

        case MENU_TCAL_POINT:
        case MENU_TCAL_POINT_WAIT:
            info->view = APP_MENU_VIEW_TCAL_POINT;
            info->number = 96U;
            info->name = "APPLY PRESSURE";
            info->value = s_edit_value;
            info->decimals = 2U;
            info->unit = DISPLAY_UNIT_MPA;
            info->index = (uint8_t)(s_tcal_ti + 1U);
            info->total = s_tcal_n;
            info->point = (uint8_t)(s_tcal_pi + 1U);
            info->point_total = s_tcal_m;
            info->filled = (uint16_t)((uint16_t)s_tcal_ti * s_tcal_m + s_tcal_pi);
            info->cells = (uint16_t)((uint16_t)s_tcal_m * s_tcal_n);
            info->waiting = (s_tcal_phase == MENU_TCAL_POINT_WAIT);
            break;

        default:
            info->view = APP_MENU_VIEW_NORMAL;
            break;
        }
        break;
#endif /* DPS_USING_SENSOR_FIT */

    case MENU_STATE_FEEDBACK:
        menu_view_fill_select(info);
        info->view = APP_MENU_VIEW_FEEDBACK;
        info->toast_ok = s_feedback_ok;
        info->toast_code = s_feedback_code;
        info->toast_detail = s_feedback_detail;
        break;

    default:
        info->view = APP_MENU_VIEW_NORMAL;
        break;
    }
}

/**
* @brief  立即刷新一屏
* @retval 无
*/
static void menu_view_refresh(void)
{
    app_menu_view_info_t info;

    menu_view_build(&info);
    app_menu_view_show(&info);
}

/**
* @brief  按节拍刷新显示（正常页 500 ms，菜单页 100 ms）
* @retval 无
* @note   菜单线程 10 ms 扫描一次；显示刷新与按键扫描解耦，避免每拍都刷 SPI。
*/
static void menu_view_tick(void)
{
    rt_tick_t now = rt_tick_get();
    rt_tick_t period = (s_state == MENU_STATE_NORMAL) ? 500U : 100U;

    if ((rt_tick_t)(now - s_view_last_tick) < rt_tick_from_millisecond((rt_int32_t)period))
    {
        return;
    }

    s_view_last_tick = now;
    menu_view_refresh();
}

/**
* @brief  菜单线程入口：10 ms 扫描按键并推进状态机
* @param  parameter 未使用
* @retval 无
*/
static void menu_thread_entry(void *parameter)
{
    (void)parameter;

#if DPS_USING_SENSOR_FIT
    menu_log_model();
#endif

    menu_view_refresh();                    /* 上电先显示正常测量页 */
    s_view_last_tick = rt_tick_get();

    for (;;)
    {
        bsp_key_scan();
        menu_process_keys();
        menu_update_state();
#if DPS_USING_SENSOR_FIT
        /* 485 前端的拟合请求在这里执行：拟合链约 604 B 栈，通信线程放不下 */
        (void)app_cal_service();
#endif
#if DPS_USING_LOG && DPS_USING_RTT
        /* 日志并入菜单线程：省一个 448 B 栈 + 120 B TCB；日志链 324 B < 本线程最深 604 B */
        app_log_service();
#endif
        menu_view_tick();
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
    s_feedback_code = 0;
    s_feedback_detail = RT_NULL;
#if DPS_USING_SENSOR_FIT
    s_view_waiting = false;
#endif
    s_view_last_tick = 0U;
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
