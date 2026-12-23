/************************************************************************************************/
/**
* @file               app_modbus.c
* @author             2088 Project
* @brief              Modbus RTU 从站实现：CRC、功能码、寄存器表、485 线程、485 标定前端。
*
**************************************************************************************************
* @attention
* 帧与寄存器约定见 app_modbus.h。寄存器表是草案 v0，正式协议文档到位后只改 s_regs[]。
*
* 线程模型：485 线程（优先级 21，栈 448 B）每 1~5 ms 轮询：
*   1. modbus_sync_config()   —— Adr/bot/Pty 变化时切换从站地址/波特率/校验（应答发完之后）；
*   2. modbus_step_calibration() —— 推进 app_cal 的设备自采 / 延迟拟合；
*   3. 收到字节且最后一个字节后静默 ≥3.5 字符 → 取帧 → app_modbus_handle() → 发送。
* 接收由 UART2 中断压环（bsp_rs485.c），ISR 不调用内核 API。
*
* 标定：485 前端只发命令、读进度；拟合（约 604 B 栈）通过 app_cal_fit_request()
* 交给菜单线程的 app_cal_service() 执行，本线程轮询结果。提交（写参数 + 落盘）在本线程完成。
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
#include <string.h>
#include <stddef.h>
#include "rtconfig.h"
#include "app_modbus.h"
#include "bsp_rs485.h"
#include "param.h"
#include "sensor.h"
#include "app_measure.h"
#include "app_cal.h"

#if DPS_USING_RS485

#if !DPS_USING_SENSOR_FIT
#error "DPS_USING_RS485=1 需要 DPS_USING_SENSOR_FIT=1：485 标定前端直接调用 app_cal（FIT=0 时整个模块为空）"
#endif

#if defined(DPS_MODBUS_SELFTEST) && (DPS_MODBUS_SELFTEST != 0) && DPS_USING_LOG
#error "DPS_MODBUS_SELFTEST=1 需要同时把 DPS_USING_LOG 设为 0：自检构建的 main 栈 640 B，避免与日志服务争 SRAM"
#endif

/*-------------------------------------------defines--------------------------------------------*/
#define MODBUS_THREAD_STACK_SIZE        (448U)       /* callgraph 最深 348 B（action → rt_kprintf）+ 64 B 余量 */
#define MODBUS_THREAD_PRIORITY          (5U)        /* 测量(4) 之后、idle(7) 之前 */
#define MODBUS_THREAD_TIMESLICE         (10U)
#define MODBUS_IDLE_POLL_MS             (5U)        /* 没有数据时的轮询周期 */
#define MODBUS_FRAME_POLL_MS            (1U)        /* 有数据、等帧间隔时的轮询周期 */

#define MODBUS_FC_READ_HOLDING          (0x03U)
#define MODBUS_FC_READ_INPUT            (0x04U)
#define MODBUS_FC_WRITE_SINGLE          (0x06U)
#define MODBUS_FC_WRITE_MULTIPLE        (0x10U)

#define MODBUS_EXC_ILLEGAL_FUNCTION     (0x01U)
#define MODBUS_EXC_ILLEGAL_ADDRESS      (0x02U)
#define MODBUS_EXC_ILLEGAL_VALUE        (0x03U)
#define MODBUS_EXC_DEVICE_FAILURE       (0x04U)

#define MODBUS_ACTION_MAGIC             (0x5AA5U)   /* 动作寄存器的确认值 */

/* 485 标定寄存器动作码（草案 v0） */
#define MODBUS_CAL_CTRL_BEGIN           (1)
#define MODBUS_CAL_CTRL_ABORT           (2)
#define MODBUS_CAL_ACT_TEMP             (10)
#define MODBUS_CAL_ACT_POINT            (11)
#define MODBUS_CAL_ACT_FIT              (12)
#define MODBUS_CAL_ACT_COMMIT           (13)

/* 标定状态（0x0206） */
#define MODBUS_CAL_IDLE                 (0U)
#define MODBUS_CAL_CAPTURING            (1U)
#define MODBUS_CAL_FITTING              (2U)
#define MODBUS_CAL_READY                (3U)
#define MODBUS_CAL_FAILED               (4U)

/* 标定采集步进：区分正在等温度点还是压力点 */
#define MODBUS_STEP_NONE                (0U)
#define MODBUS_STEP_TEMP                (1U)
#define MODBUS_STEP_POINT               (2U)

/*-----------------------------------------type define------------------------------------------*/
/**
* @brief  寄存器来源（决定读写走哪条路径）
*/
typedef enum
{
    MB_SRC_VERSION = 0,
    MB_SRC_STATUS,
    MB_SRC_PRESSURE,
    MB_SRC_RAW_LO,
    MB_SRC_RAW_HI,
    MB_SRC_TEMP,
    MB_SRC_MODEL,
    MB_SRC_PARAM,                       /**< 参数工作副本字段（offset 为字段偏移） */
    MB_SRC_ZERO_OFFSET,                 /**< 零点补偿：内部 kPa，协议 0.01 MPa */
    MB_SRC_PRESSURE_PARAM,              /**< 压力类参数（oFS/dPL/dPH/bSL/bSH）：kPa ↔ 0.01 MPa */
    MB_SRC_ACT_ZERO,                    /**< 动作：零点清零 */
    MB_SRC_ACT_FACTORY,                 /**< 动作：恢复出厂 */
    MB_SRC_CAL_M,
    MB_SRC_CAL_N,
    MB_SRC_CAL_TI,
    MB_SRC_CAL_PI,
    MB_SRC_CAL_PRESSURE,                /**< 动作：写当前 pi 的压力点值 */
    MB_SRC_CAL_CONTROL,                 /**< 动作：开/关标定会话 */
    MB_SRC_CAL_ACTION,                  /**< 动作：采温度点/采压力点/拟合/提交 */
    MB_SRC_CAL_STATE,
    MB_SRC_CAL_FAIL,
    MB_SRC_CAL_PROGRESS
} mb_src_t;

/**
* @brief  一个 16 位保持寄存器
*/
typedef struct
{
    uint16_t addr;                      /**< 寄存器地址（PDU 地址，0 起） */
    uint8_t  access;                    /**< MB_ACC_* */
    uint8_t  source;                    /**< mb_src_t */
    uint16_t offset;                    /**< MB_SRC_PARAM 时为字段偏移 */
    int16_t  min_value;                 /**< 写下限（S16 口径） */
    int16_t  max_value;                 /**< 写上限 */
    uint8_t  flags;                     /**< MB_F_* */
} mb_reg_t;

/*-------------------------------------------defines（访问/标志）------------------------------*/
#define MB_ACC_R                       (0x01U)
#define MB_ACC_W                       (0x02U)
#define MB_ACC_RW                      (MB_ACC_R | MB_ACC_W)
#define MB_F_SAVE                      (0x01U)   /* 写后 param_save() */
#define MB_F_SERIAL                    (0x02U)   /* 影响 Adr/bot/Pty */

/*-------------------------------------------variables------------------------------------------*/
/**
* @brief  寄存器表（草案 v0，待正式协议文档）
* @note   全部为 16 位寄存器；有符号值按 S16 解释（原始码高字、温度、零点）。
*         参数地址与 P 号不是一一对应的十进制值，改表时同步更新文档。
*/
static const mb_reg_t s_regs[] =
{
    /* 设备信息 / 实时值 */
    { 0x0000U, MB_ACC_R,  MB_SRC_VERSION,          0U, 0, 0, 0U },
    { 0x0001U, MB_ACC_R,  MB_SRC_STATUS,           0U, 0, 0, 0U },
    { 0x0002U, MB_ACC_R,  MB_SRC_PRESSURE,         0U, 0, 0, 0U },
    { 0x0004U, MB_ACC_R,  MB_SRC_RAW_LO,           0U, 0, 0, 0U },
    { 0x0005U, MB_ACC_R,  MB_SRC_RAW_HI,           0U, 0, 0, 0U },
    { 0x0006U, MB_ACC_R,  MB_SRC_TEMP,             0U, 0, 0, 0U },
    { 0x0007U, MB_ACC_R,  MB_SRC_MODEL,            0U, 0, 0, 0U },

    /* 参数（文档菜单项）：写后立即落盘 */
    { 0x0015U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, slave_addr),         1,    247,  MB_F_SAVE | MB_F_SERIAL },
    { 0x0016U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, baud_code),          0,    7,    MB_F_SAVE | MB_F_SERIAL },
    { 0x0017U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, parity),             0,    2,    MB_F_SAVE | MB_F_SERIAL },
    { 0x0018U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, filter_level),       0,    2,    MB_F_SAVE },
    { 0x0019U, MB_ACC_RW, MB_SRC_ZERO_OFFSET,  0U, -9999, 9999, MB_F_SAVE },
    { 0x001AU, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, user_unit),          0,    (int32_t)(PARAM_UNIT_COUNT - 1U), MB_F_SAVE },
    { 0x001BU, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, user_dot),           0,    PARAM_DECIMAL_MAX, MB_F_SAVE },
    { 0x001CU, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, display_sho),        0,    2,    MB_F_SAVE },
    { 0x001DU, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, alarm_enable),       0,    1,    MB_F_SAVE },
    { 0x001EU, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, coeff_x10000),       1,    19999, MB_F_SAVE },
    { 0x001FU, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, endianness),         0,    1,    MB_F_SAVE },

    { 0x0030U, MB_ACC_RW, MB_SRC_PRESSURE_PARAM, (uint16_t)offsetof(dps_param_t, offset),        -9999, 9999, MB_F_SAVE },
    { 0x0031U, MB_ACC_RW, MB_SRC_PRESSURE_PARAM, (uint16_t)offsetof(dps_param_t, range_low),     -9999, 9999, MB_F_SAVE },
    { 0x0032U, MB_ACC_RW, MB_SRC_PRESSURE_PARAM, (uint16_t)offsetof(dps_param_t, range_high),    -9999, 9999, MB_F_SAVE },
    { 0x0033U, MB_ACC_RW, MB_SRC_PRESSURE_PARAM, (uint16_t)offsetof(dps_param_t, range_out_low), -9999, 9999, MB_F_SAVE },
    { 0x0034U, MB_ACC_RW, MB_SRC_PRESSURE_PARAM, (uint16_t)offsetof(dps_param_t, range_out_high),-9999, 9999, MB_F_SAVE },
    { 0x0035U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, pga),                1,    128,  MB_F_SAVE },
    { 0x0036U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, cal_point_count),    2,    5,    MB_F_SAVE },
    { 0x0037U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, zero_suppress),      0,    100,  MB_F_SAVE },
    { 0x0038U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, factory_unit),       0,    10,   MB_F_SAVE },
    { 0x0039U, MB_ACC_RW, MB_SRC_PARAM, (uint16_t)offsetof(dps_param_t, factory_dot),        0,    4,    MB_F_SAVE },

    /* 动作命令 */
    { 0x0020U, MB_ACC_W,  MB_SRC_ACT_ZERO,         0U, 0, 0, 0U },
    { 0x0021U, MB_ACC_W,  MB_SRC_ACT_FACTORY,      0U, 0, 0, 0U },

    /* 485 标定（设备自采） */
    { 0x0200U, MB_ACC_W,  MB_SRC_CAL_CONTROL,      0U, 0, 0, 0U },
    { 0x0201U, MB_ACC_RW, MB_SRC_CAL_M,            0U, APP_CAL_M_MIN, APP_CAL_M_MAX, 0U },
    { 0x0202U, MB_ACC_RW, MB_SRC_CAL_N,            0U, 1, APP_CAL_N_MAX, 0U },
    { 0x0203U, MB_ACC_W,  MB_SRC_CAL_ACTION,       0U, 0, 0, 0U },
    { 0x0204U, MB_ACC_RW, MB_SRC_CAL_TI,           0U, 0, (APP_CAL_N_MAX - 1), 0U },
    { 0x0205U, MB_ACC_RW, MB_SRC_CAL_PI,           0U, 0, (APP_CAL_M_MAX - 1), 0U },
    { 0x0206U, MB_ACC_R,  MB_SRC_CAL_STATE,        0U, 0, 0, 0U },
    { 0x0207U, MB_ACC_R,  MB_SRC_CAL_FAIL,         0U, 0, 0, 0U },
    { 0x0208U, MB_ACC_R,  MB_SRC_CAL_PROGRESS,     0U, 0, 0, 0U },
    { 0x0209U, MB_ACC_RW, MB_SRC_CAL_PRESSURE,     0U, 0, (SENSOR_PRESSURE_MAX / 10), 0U },
};

#define MODBUS_REG_COUNT               ((uint16_t)(sizeof(s_regs) / sizeof(s_regs[0])))

static const uint32_t s_baud_table[PARAM_BAUD_COUNT] =
{
    1200U, 2400U, 4800U, 9600U, 19200U, 38400U, 57600U, 115200U
};

static struct rt_thread s_modbus_thread;
static rt_uint8_t       s_modbus_stack[MODBUS_THREAD_STACK_SIZE];
static uint8_t          s_req[APP_MODBUS_MAX_FRAME];
static uint8_t          s_resp[APP_MODBUS_MAX_RESPONSE];

static uint8_t  s_slave_addr = 0U;                      /* 0 = 未同步，init 时强制同步一次 */
static uint32_t s_baud = 0U;
static uint8_t  s_parity = 0xFFU;                       /* 0xFF = 未同步 */
static uint8_t  s_gap_ticks = 5U;

/* 485 标定前端状态 */
static uint8_t  s_cal_m = 5U;
static uint8_t  s_cal_n = 3U;
static uint8_t  s_cal_ti = 0U;
static uint8_t  s_cal_pi = 0U;
static uint8_t  s_cal_state = MODBUS_CAL_IDLE;
static uint8_t  s_cal_step = MODBUS_STEP_NONE;
static int16_t  s_cal_fail = 0;

/* 错误统计（限流打印） */
static uint16_t s_crc_errors;
static uint16_t s_addr_errors;
static uint16_t s_hw_errors_seen;
static uint16_t s_crc_errors_seen;
static uint16_t s_addr_errors_seen;
static rt_tick_t s_error_log_tick;

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  CRC-16/MODBUS（初值 0xFFFF、多项式 0xA001）
* @param  buf 数据
* @param  len 字节数
* @retval uint16_t CRC
*/
static uint16_t modbus_crc16(const uint8_t *buf, uint16_t len)
{
    uint16_t crc = 0xFFFFU;
    uint16_t i;
    uint8_t bit;

    for (i = 0U; i < len; i++)
    {
        crc ^= (uint16_t)buf[i];
        for (bit = 0U; bit < 8U; bit++)
        {
            if ((crc & 1U) != 0U)
            {
                crc = (uint16_t)((crc >> 1U) ^ 0xA001U);
            }
            else
            {
                crc = (uint16_t)(crc >> 1U);
            }
        }
    }

    return crc;
}

/**
* @brief  在帧尾追加 CRC（低字节在前）
* @param  buf 帧
* @param  len 不含 CRC 的长度
* @retval 无
*/
static void modbus_put_crc(uint8_t *buf, uint16_t len)
{
    uint16_t crc = modbus_crc16(buf, len);

    buf[len] = (uint8_t)(crc & 0xFFU);
    buf[len + 1U] = (uint8_t)(crc >> 8U);
}

/**
* @brief  组装异常应答
* @param  slave 从站地址
* @param  fc    功能码
* @param  code  异常码
* @param  resp  应答缓冲
* @retval uint16_t 应答长度（恒为 5）
*/
static uint16_t modbus_exception(uint8_t slave, uint8_t fc, uint8_t code, uint8_t *resp)
{
    resp[0] = slave;
    resp[1] = (uint8_t)(fc | 0x80U);
    resp[2] = code;
    modbus_put_crc(resp, 3U);

    return 5U;
}

/**
* @brief  按地址找寄存器描述
* @param  addr 寄存器地址
* @retval const mb_reg_t* 描述；未映射返回 RT_NULL
*/
static const mb_reg_t *modbus_find(uint16_t addr)
{
    uint16_t i;

    for (i = 0U; i < MODBUS_REG_COUNT; i++)
    {
        if (s_regs[i].addr == addr)
        {
            return &s_regs[i];
        }
    }

    return RT_NULL;
}

/**
* @brief  内部压力 kPa → 协议 0.01 MPa（四舍五入，负数对称）
* @param  kpa 压力，kPa
* @retval int32_t 压力，0.01 MPa
* @note   485 寄存器表沿用文档草案的单位（0.01 MPa）；固件内部已改为 kPa，
*         所有压力类寄存器都在这里换算，引擎和寄存器表不需要改口径。
*/
static int32_t modbus_kpa_to_centi_mpa(int32_t kpa)
{
    if (kpa >= 0)
    {
        return (kpa + 5) / 10;
    }

    return -((-kpa + 5) / 10);
}

/**
* @brief  协议 0.01 MPa → 内部压力 kPa
* @param  value 压力，0.01 MPa（零点补偿允许负值）
* @retval int32_t 压力，kPa；幅值超过 SENSOR_PRESSURE_MAX 时对称钳位
*/
static int32_t modbus_centi_mpa_to_kpa(int32_t value)
{
    if (value > (SENSOR_PRESSURE_MAX / 10))
    {
        value = (SENSOR_PRESSURE_MAX / 10);
    }
    if (value < -(SENSOR_PRESSURE_MAX / 10))
    {
        value = -(SENSOR_PRESSURE_MAX / 10);
    }

    return value * 10;
}

/**
* @brief  设备状态位（0x0001）
* @retval uint16_t bit0 采样有效、bit1 标定有效、bit2 饱和、bit3 温度有效、bit4 标定会话中
*/
static uint16_t modbus_status_bits(void)
{
    app_measure_t measure;
    app_cal_info_t info;
    int32_t temperature;
    uint16_t bits = 0U;

    app_measure_snapshot(&measure);
    if (measure.valid)
    {
        bits |= 0x0001U;
    }
    if (sensor_calibration_valid(param_get()))
    {
        bits |= 0x0002U;
    }
    if (measure.saturated)
    {
        bits |= 0x0004U;
    }
    if (sensor_get_temperature(&temperature))
    {
        bits |= 0x0008U;
    }
    app_cal_get_info(&info);
    if (info.active)
    {
        bits |= 0x0010U;
    }

    return bits;
}

/**
* @brief  读一个寄存器（未映射填 0）
* @param  addr 寄存器地址
* @retval uint16_t 值
*/
static uint16_t modbus_read_value(uint16_t addr)
{
    const mb_reg_t *reg = modbus_find(addr);
    app_measure_t measure;
    const dps_param_t *param = param_get();
    app_cal_info_t info;
    int32_t temperature;

    if (reg == RT_NULL)
    {
        return 0U;                                     /* 读未映射：填 0 */
    }

    switch (reg->source)
    {
    case MB_SRC_VERSION:
        return (uint16_t)APP_MODBUS_VERSION;

    case MB_SRC_STATUS:
        return modbus_status_bits();

    case MB_SRC_PRESSURE:
        app_measure_snapshot(&measure);
        return (uint16_t)modbus_kpa_to_centi_mpa(measure.pressure);

    case MB_SRC_RAW_LO:
        app_measure_snapshot(&measure);
        return (uint16_t)((uint32_t)measure.raw & 0xFFFFU);

    case MB_SRC_RAW_HI:
        app_measure_snapshot(&measure);
        return (uint16_t)((uint32_t)measure.raw >> 16U);

    case MB_SRC_TEMP:
        return sensor_get_temperature(&temperature) ? (uint16_t)temperature : 0x8000U;

    case MB_SRC_MODEL:
        return (uint16_t)(((param->cal_model_m & 0xFF) << 8) | (param->cal_model_n & 0xFF));

    case MB_SRC_PARAM:
        return (uint16_t)(*(const int32_t *)((const uint8_t *)param + reg->offset));

    case MB_SRC_ZERO_OFFSET:
        return (uint16_t)modbus_kpa_to_centi_mpa(param->zero_offset);

    case MB_SRC_PRESSURE_PARAM:
        return (uint16_t)modbus_kpa_to_centi_mpa(*(const int32_t *)((const uint8_t *)param + reg->offset));

    case MB_SRC_CAL_M:
        return s_cal_m;

    case MB_SRC_CAL_N:
        return s_cal_n;

    case MB_SRC_CAL_TI:
        return s_cal_ti;

    case MB_SRC_CAL_PI:
        return s_cal_pi;

    case MB_SRC_CAL_STATE:
        return s_cal_state;

    case MB_SRC_CAL_FAIL:
        return (uint16_t)s_cal_fail;

    case MB_SRC_CAL_PRESSURE:
    {
        const sensor_cal_grid_t *grid = app_cal_grid();

        if ((grid != RT_NULL) && (s_cal_pi < grid->p_count))
        {
            return (uint16_t)modbus_kpa_to_centi_mpa(grid->p[s_cal_pi]);
        }

        return 0U;
    }

    case MB_SRC_CAL_PROGRESS:
        app_cal_get_info(&info);
        return (uint16_t)(((uint16_t)(info.m * info.n) << 8) | info.captured);

    default:
        return 0U;
    }
}

/**
* @brief  写值合法性校验（S16 口径）
* @param  reg   寄存器描述
* @param  value 原始 16 位值
* @retval true=合法
*/
static bool modbus_value_ok(const mb_reg_t *reg, uint16_t value)
{
    int32_t v = (int32_t)(int16_t)value;

    switch (reg->source)
    {
    case MB_SRC_ACT_ZERO:
    case MB_SRC_ACT_FACTORY:
        return (value == MODBUS_ACTION_MAGIC);

    case MB_SRC_CAL_CONTROL:
        return ((v == MODBUS_CAL_CTRL_BEGIN) || (v == MODBUS_CAL_CTRL_ABORT));

    case MB_SRC_CAL_ACTION:
        return ((v >= MODBUS_CAL_ACT_TEMP) && (v <= MODBUS_CAL_ACT_COMMIT));

    case MB_SRC_PARAM:
        if (reg->offset == (uint16_t)offsetof(dps_param_t, cal_point_count))
        {
            return ((v == 2) || (v == 3) || (v == 5));
        }
        return ((v >= reg->min_value) && (v <= reg->max_value));

    case MB_SRC_ZERO_OFFSET:
    case MB_SRC_PRESSURE_PARAM:
    case MB_SRC_CAL_M:
    case MB_SRC_CAL_N:
    case MB_SRC_CAL_TI:
    case MB_SRC_CAL_PI:
    case MB_SRC_CAL_PRESSURE:
        return ((v >= reg->min_value) && (v <= reg->max_value));

    default:
        return false;
    }
}

/**
* @brief  记录标定失败（采集进行中不打断）
* @param  status 失败返回码
* @retval 无
* @note   采集正在步进时保持 CAPTURING：否则 modbus_step_calibration() 不再 poll，
*          app_cal 的内部采集会一直占着，后续所有采集都返回 ERR_BUSY。
*/
static void modbus_cal_fail(app_cal_status_t status)
{
    if (s_cal_state == MODBUS_CAL_CAPTURING)
    {
        return;
    }

    s_cal_state = MODBUS_CAL_FAILED;
    s_cal_fail = (int16_t)status;
}

/**
* @brief  执行一个动作寄存器
* @param  reg   寄存器描述
* @param  value 原始 16 位值
* @retval uint8_t 0=成功，否则为异常码
*/
static uint8_t modbus_exec_action(const mb_reg_t *reg, uint16_t value)
{
    const sensor_cal_model_t *model = RT_NULL;
    app_cal_status_t cal_status = APP_CAL_ERR_STATE;
    param_status_t param_status;
    int32_t pressure;

    switch (reg->source)
    {
    case MB_SRC_ACT_ZERO:
        if (!sensor_calibration_valid(param_get()))
        {
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        /* 用测量线程维护的“未减零点压力”快照：本线程栈放不下曲面模型反解的浮点链 */
        if (sensor_get_last_pressure(&pressure) != SENSOR_OK)
        {
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        param_get()->zero_offset_backup = param_get()->zero_offset;
        param_get()->zero_backup_valid = 1;
        param_get()->zero_offset = pressure;
        if (param_save() != PARAM_OK)
        {
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        rt_kprintf("rs485: zero offset=%d\r\n", (int)pressure);
        return 0U;

    case MB_SRC_ACT_FACTORY:
        if (param_factory_reset() != PARAM_OK)
        {
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        rt_kprintf("rs485: factory reset\r\n");
        return 0U;

    case MB_SRC_CAL_CONTROL:
        if ((int32_t)(int16_t)value == MODBUS_CAL_CTRL_BEGIN)
        {
            cal_status = app_cal_begin(APP_CAL_OWNER_HOST, s_cal_m, s_cal_n);
            s_cal_step = MODBUS_STEP_NONE;
        }
        else
        {
            cal_status = app_cal_abort(APP_CAL_OWNER_HOST);
            s_cal_step = MODBUS_STEP_NONE;
        }
        if (cal_status != APP_CAL_OK)
        {
            modbus_cal_fail(cal_status);
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        s_cal_state = MODBUS_CAL_IDLE;
        s_cal_fail = 0;
        rt_kprintf("rs485: cal %s m=%u n=%u\r\n",
                   ((int32_t)(int16_t)value == MODBUS_CAL_CTRL_BEGIN) ? "begin" : "abort",
                   (unsigned int)s_cal_m, (unsigned int)s_cal_n);
        return 0U;

    case MB_SRC_CAL_PRESSURE:
        cal_status = app_cal_set_pressure(APP_CAL_OWNER_HOST, s_cal_pi,
                                          modbus_centi_mpa_to_kpa((int32_t)(int16_t)value));
        if (cal_status != APP_CAL_OK)
        {
            modbus_cal_fail(cal_status);

            return MODBUS_EXC_DEVICE_FAILURE;
        }
        s_cal_fail = 0;

        return 0U;

    case MB_SRC_CAL_ACTION:
        switch ((int32_t)(int16_t)value)
        {
        case MODBUS_CAL_ACT_TEMP:
            cal_status = app_cal_temp_capture_start(APP_CAL_OWNER_HOST, s_cal_ti);
            if (cal_status == APP_CAL_OK)
            {
                s_cal_state = MODBUS_CAL_CAPTURING;
                s_cal_step = MODBUS_STEP_TEMP;
                s_cal_fail = 0;
                return 0U;
            }
            break;

        case MODBUS_CAL_ACT_POINT:
            cal_status = app_cal_point_capture_start(APP_CAL_OWNER_HOST, s_cal_pi, s_cal_ti);
            if (cal_status == APP_CAL_OK)
            {
                s_cal_state = MODBUS_CAL_CAPTURING;
                s_cal_step = MODBUS_STEP_POINT;
                s_cal_fail = 0;
                return 0U;
            }
            break;

        case MODBUS_CAL_ACT_FIT:
            if (s_cal_state == MODBUS_CAL_READY)
            {
                return 0U;                             /* 已拟合过，直接读结果 */
            }
            cal_status = app_cal_fit_request(APP_CAL_OWNER_HOST);
            if (cal_status == APP_CAL_OK)
            {
                s_cal_state = MODBUS_CAL_FITTING;
                s_cal_fail = 0;
                return 0U;
            }
            break;

        case MODBUS_CAL_ACT_COMMIT:
            if (s_cal_state != MODBUS_CAL_READY)
            {
                return MODBUS_EXC_DEVICE_FAILURE;
            }
            cal_status = app_cal_fit_result(APP_CAL_OWNER_HOST, &model, RT_NULL);
            if (cal_status != APP_CAL_OK)
            {
                modbus_cal_fail(cal_status);
                return MODBUS_EXC_DEVICE_FAILURE;
            }
            param_status = app_cal_commit(APP_CAL_OWNER_HOST, model);
            if (param_status != PARAM_OK)
            {
                s_cal_state = MODBUS_CAL_FAILED;       /* 提交前已确认状态是 READY，不在采集步进中 */
                s_cal_fail = (int16_t)param_status;
                return MODBUS_EXC_DEVICE_FAILURE;
            }
            s_cal_state = MODBUS_CAL_IDLE;
            s_cal_fail = 0;
            rt_kprintf("rs485: cal committed\r\n");
            return 0U;

        default:
            break;
        }

        modbus_cal_fail(cal_status);
        return MODBUS_EXC_DEVICE_FAILURE;

    default:
        return MODBUS_EXC_ILLEGAL_ADDRESS;
    }
}

/**
* @brief  把值写入寄存器（只处理参数/标定设置类，动作寄存器另走 modbus_exec_action）
* @param  reg   寄存器描述
* @param  value 原始 16 位值
* @retval 无
*/
static void modbus_store(const mb_reg_t *reg, uint16_t value)
{
    int32_t v = (int32_t)(int16_t)value;

    switch (reg->source)
    {
    case MB_SRC_PARAM:
        *(int32_t *)((uint8_t *)param_get() + reg->offset) = v;
        break;

    case MB_SRC_ZERO_OFFSET:
        /* 485 按 0.01 MPa 写，参数内部是 kPa */
        param_get()->zero_offset = modbus_centi_mpa_to_kpa(v);
        break;

    case MB_SRC_PRESSURE_PARAM:
        *(int32_t *)((uint8_t *)param_get() + reg->offset) = modbus_centi_mpa_to_kpa(v);
        break;

    case MB_SRC_CAL_M:
        s_cal_m = (uint8_t)v;
        break;

    case MB_SRC_CAL_N:
        s_cal_n = (uint8_t)v;
        break;

    case MB_SRC_CAL_TI:
        s_cal_ti = (uint8_t)v;
        break;

    case MB_SRC_CAL_PI:
        s_cal_pi = (uint8_t)v;
        break;

    default:
        break;
    }
}

/**
* @brief  是否是动作寄存器
* @param  reg 寄存器描述
* @retval true=动作
*/
static bool modbus_is_action(const mb_reg_t *reg)
{
    return ((reg->source == MB_SRC_ACT_ZERO) || (reg->source == MB_SRC_ACT_FACTORY) ||
            (reg->source == MB_SRC_CAL_CONTROL) || (reg->source == MB_SRC_CAL_ACTION) ||
            (reg->source == MB_SRC_CAL_PRESSURE));
}

/**
* @brief  测量输出类寄存器（LAg 字节序只作用于这些值）
*/
static bool modbus_is_measure_source(uint8_t source)
{
    return ((source == MB_SRC_PRESSURE) || (source == MB_SRC_RAW_LO) ||
            (source == MB_SRC_RAW_HI) || (source == MB_SRC_TEMP));
}

/**
* @brief  读保持/输入寄存器（FC03/FC04）
* @param  req 请求帧
* @param  fc  功能码
* @param  resp 应答缓冲
* @retval uint16_t 应答长度
*/
static uint16_t modbus_read_regs(const uint8_t *req, uint8_t fc, uint8_t *resp)
{
    uint16_t start = (uint16_t)(((uint16_t)req[2] << 8) | req[3]);
    uint16_t qty = (uint16_t)(((uint16_t)req[4] << 8) | req[5]);
    uint16_t i;
    bool little = (param_get()->endianness == PARAM_ENDIAN_LITTLE);

    if ((qty == 0U) || (qty > APP_MODBUS_MAX_READ_REGS))
    {
        return modbus_exception(req[0], fc, MODBUS_EXC_ILLEGAL_VALUE, resp);
    }

    resp[0] = req[0];
    resp[1] = fc;
    resp[2] = (uint8_t)(qty * 2U);
    for (i = 0U; i < qty; i++)
    {
        uint16_t addr = (uint16_t)(start + i);
        const mb_reg_t *reg = modbus_find(addr);
        uint16_t value = modbus_read_value(addr);

        if (little && (reg != RT_NULL) && modbus_is_measure_source(reg->source))
        {
            value = (uint16_t)((value >> 8U) | (value << 8U));
        }

        resp[3U + (i * 2U)] = (uint8_t)(value >> 8U);
        resp[4U + (i * 2U)] = (uint8_t)(value & 0xFFU);
    }
    modbus_put_crc(resp, (uint16_t)(3U + (qty * 2U)));

    return (uint16_t)(5U + (qty * 2U));
}

/**
* @brief  写单个寄存器（FC06），成功后立即落盘
* @param  req       请求帧
* @param  broadcast 广播帧（只执行不应答）
* @param  resp      应答缓冲
* @retval uint16_t 应答长度
*/
static uint16_t modbus_write_single(const uint8_t *req, bool broadcast, uint8_t *resp)
{
    uint16_t addr = (uint16_t)(((uint16_t)req[2] << 8) | req[3]);
    uint16_t value = (uint16_t)(((uint16_t)req[4] << 8) | req[5]);
    const mb_reg_t *reg = modbus_find(addr);
    uint8_t exc;
    rt_base_t level;

    if ((reg == RT_NULL) || ((reg->access & MB_ACC_W) == 0U))
    {
        return broadcast ? 0U
                         : modbus_exception(req[0], MODBUS_FC_WRITE_SINGLE, MODBUS_EXC_ILLEGAL_ADDRESS, resp);
    }
    if (!modbus_value_ok(reg, value))
    {
        return broadcast ? 0U
                         : modbus_exception(req[0], MODBUS_FC_WRITE_SINGLE, MODBUS_EXC_ILLEGAL_VALUE, resp);
    }

    if (modbus_is_action(reg))
    {
        exc = modbus_exec_action(reg, value);
        if (exc != 0U)
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_SINGLE, exc, resp);
        }
    }
    else
    {
        level = rt_hw_interrupt_disable();
        modbus_store(reg, value);
        rt_hw_interrupt_enable(level);

        if ((reg->flags & MB_F_SAVE) != 0U)
        {
            if (param_save() != PARAM_OK)
            {
                return broadcast ? 0U
                                 : modbus_exception(req[0], MODBUS_FC_WRITE_SINGLE, MODBUS_EXC_DEVICE_FAILURE, resp);
            }
        }
    }

    if (broadcast)
    {
        return 0U;
    }

    memcpy(resp, req, 6U);
    modbus_put_crc(resp, 6U);

    return 8U;
}

/**
* @brief  写多个寄存器（FC16）：先整段校验，全部通过才落值；一帧只落盘一次
* @param  req       请求帧
* @param  len       请求长度
* @param  broadcast 广播帧（只执行不应答）
* @param  resp      应答缓冲
* @retval uint16_t 应答长度
*/
static uint16_t modbus_write_multiple(const uint8_t *req, uint16_t len, bool broadcast, uint8_t *resp)
{
    uint16_t start = (uint16_t)(((uint16_t)req[2] << 8) | req[3]);
    uint16_t qty = (uint16_t)(((uint16_t)req[4] << 8) | req[5]);
    uint8_t byte_count = req[6];
    const mb_reg_t *reg;
    uint16_t i;
    uint8_t exc;
    bool need_save = false;
    rt_base_t level;

    if ((qty == 0U) || (qty > APP_MODBUS_MAX_READ_REGS) ||
        (byte_count != (uint8_t)(qty * 2U)) || (len != (uint16_t)(9U + byte_count)))
    {
        return broadcast ? 0U
                         : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_ILLEGAL_VALUE, resp);
    }

    /* 第一遍：整段校验（地址、可写、取值），任一不合规整帧拒绝 */
    for (i = 0U; i < qty; i++)
    {
        uint16_t value = (uint16_t)(((uint16_t)req[7U + (i * 2U)] << 8) | req[8U + (i * 2U)]);

        reg = modbus_find((uint16_t)(start + i));
        if ((reg == RT_NULL) || ((reg->access & MB_ACC_W) == 0U))
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_ILLEGAL_ADDRESS, resp);
        }
        if (!modbus_value_ok(reg, value))
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_ILLEGAL_VALUE, resp);
        }
    }

    /* 第二遍：非动作寄存器在临界区里一次写完，避免菜单线程读到半套值 */
    level = rt_hw_interrupt_disable();
    for (i = 0U; i < qty; i++)
    {
        uint16_t value = (uint16_t)(((uint16_t)req[7U + (i * 2U)] << 8) | req[8U + (i * 2U)]);

        reg = modbus_find((uint16_t)(start + i));
        if (!modbus_is_action(reg))
        {
            modbus_store(reg, value);
            if ((reg->flags & MB_F_SAVE) != 0U)
            {
                need_save = true;
            }
        }
    }
    rt_hw_interrupt_enable(level);

    /* 动作寄存器在临界区外执行（可能要落盘、要读传感器） */
    for (i = 0U; i < qty; i++)
    {
        uint16_t value = (uint16_t)(((uint16_t)req[7U + (i * 2U)] << 8) | req[8U + (i * 2U)]);

        reg = modbus_find((uint16_t)(start + i));
        if (modbus_is_action(reg))
        {
            exc = modbus_exec_action(reg, value);
            if (exc != 0U)
            {
                return broadcast ? 0U
                                 : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, exc, resp);
            }
        }
    }

    if (need_save && (param_save() != PARAM_OK))
    {
        return broadcast ? 0U
                         : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_DEVICE_FAILURE, resp);
    }

    if (broadcast)
    {
        return 0U;
    }

    resp[0] = req[0];
    resp[1] = MODBUS_FC_WRITE_MULTIPLE;
    resp[2] = req[2];
    resp[3] = req[3];
    resp[4] = req[4];
    resp[5] = req[5];
    modbus_put_crc(resp, 6U);

    return 8U;
}

/**
* @brief  处理一帧 Modbus RTU 请求
* @param  req  请求帧
* @param  len  长度
* @param  resp 应答缓冲
* @retval uint16_t 应答长度；0=不应答
*/
uint16_t app_modbus_handle(const uint8_t *req, uint16_t len, uint8_t *resp)
{
    uint16_t crc;
    uint16_t recv_crc;
    uint8_t fc;
    bool broadcast;

    if ((req == RT_NULL) || (resp == RT_NULL) ||
        (len < 4U) || (len > APP_MODBUS_MAX_FRAME))
    {
        return 0U;
    }

    crc = modbus_crc16(req, (uint16_t)(len - 2U));
    recv_crc = (uint16_t)(((uint16_t)req[len - 1U] << 8) | req[len - 2U]);
    if (crc != recv_crc)
    {
        s_crc_errors++;
        return 0U;                                     /* 坏 CRC：静默丢弃 */
    }

    broadcast = (req[0] == 0U);
    if (!broadcast && (req[0] != s_slave_addr))
    {
        s_addr_errors++;
        return 0U;                                     /* 不是本机地址：静默丢弃 */
    }

    fc = req[1];

    switch (fc)
    {
    case MODBUS_FC_READ_HOLDING:
    case MODBUS_FC_READ_INPUT:
        if (broadcast || (len != 8U))
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], fc, MODBUS_EXC_ILLEGAL_VALUE, resp);
        }
        return modbus_read_regs(req, fc, resp);

    case MODBUS_FC_WRITE_SINGLE:
        if (len != 8U)
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], fc, MODBUS_EXC_ILLEGAL_VALUE, resp);
        }
        return modbus_write_single(req, broadcast, resp);

    case MODBUS_FC_WRITE_MULTIPLE:
        if (len < 9U)
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], fc, MODBUS_EXC_ILLEGAL_VALUE, resp);
        }
        return modbus_write_multiple(req, len, broadcast, resp);

    default:
        return broadcast ? 0U
                         : modbus_exception(req[0], fc, MODBUS_EXC_ILLEGAL_FUNCTION, resp);
    }
}

/**
* @brief  推进 485 标定的设备自采 / 拟合
* @retval 无
*/
static void modbus_step_calibration(void)
{
    app_cal_status_t status;

    if (s_cal_state == MODBUS_CAL_CAPTURING)
    {
        status = (s_cal_step == MODBUS_STEP_TEMP) ? app_cal_temp_capture_poll()
                                                  : app_cal_point_capture_poll();
        if (status == APP_CAL_BUSY)
        {
            return;
        }

        s_cal_step = MODBUS_STEP_NONE;
        if (status == APP_CAL_OK)
        {
            s_cal_state = MODBUS_CAL_IDLE;
            s_cal_fail = 0;
        }
        else
        {
            s_cal_state = MODBUS_CAL_FAILED;
            s_cal_fail = (status == APP_CAL_ERR_DATA) ? (int16_t)app_cal_last_fail()
                                                      : (int16_t)status;
        }
    }
    else if (s_cal_state == MODBUS_CAL_FITTING)
    {
        status = app_cal_fit_result(APP_CAL_OWNER_HOST, RT_NULL, RT_NULL);
        if (status == APP_CAL_BUSY)
        {
            return;
        }

        if (status == APP_CAL_OK)
        {
            s_cal_state = MODBUS_CAL_READY;
            s_cal_fail = 0;
        }
        else
        {
            s_cal_state = MODBUS_CAL_FAILED;
            s_cal_fail = (int16_t)status;
        }
    }
    else
    {
        /* 空闲 */
    }
}

/**
* @brief  按 Adr/bot/Pty 同步从站地址、波特率与校验
* @retval 无
* @note   写 Adr/bot/Pty 的应答发完之后才执行（循环开头调用），避免应答用新配置发出。
*/
static void modbus_sync_config(void)
{
    const dps_param_t *param = param_get();
    uint8_t addr;
    uint8_t code;
    uint8_t parity;
    uint32_t baud;
    uint32_t char_bits;

    addr = ((param->slave_addr >= 1) && (param->slave_addr <= 247))
               ? (uint8_t)param->slave_addr : 1U;
    code = ((param->baud_code >= 0) && (param->baud_code < (int32_t)PARAM_BAUD_COUNT))
               ? (uint8_t)param->baud_code : PARAM_BAUD_DEFAULT_CODE;
    parity = ((param->parity >= 0) && (param->parity <= 2)) ? (uint8_t)param->parity : 0U;
    baud = s_baud_table[code];

    if ((addr == s_slave_addr) && (baud == s_baud) && (parity == s_parity))
    {
        return;
    }

    if (baud != s_baud)
    {
        (void)bsp_rs485_set_baud(baud);
    }
    if (parity != s_parity)
    {
        (void)bsp_rs485_set_parity(parity);
    }

    s_slave_addr = addr;
    s_baud = baud;
    s_parity = parity;

    char_bits = (parity == 0U) ? 10U : 11U;
    s_gap_ticks = (uint8_t)((3500U * char_bits + baud - 1U) / baud);   /* 3.5 字符，ms 向上取整 */
    if (s_gap_ticks == 0U)
    {
        s_gap_ticks = 1U;
    }

    rt_kprintf("rs485: modbus slave addr=%u baud=%u %s\r\n",
               (unsigned int)s_slave_addr, (unsigned int)s_baud,
               (parity == 0U) ? "8N1" : ((parity == 1U) ? "8E1" : "8O1"));
}

/**
* @brief  错误计数限流上报（最多 10 s 一条）
* @retval 无
*/
static void modbus_report_errors(void)
{
    uint16_t hw = bsp_rs485_rx_errors();
    rt_tick_t now = rt_tick_get();

    if ((hw == s_hw_errors_seen) && (s_crc_errors == s_crc_errors_seen) &&
        (s_addr_errors == s_addr_errors_seen))
    {
        return;
    }
    if ((s_error_log_tick != 0U) && ((rt_tick_t)(now - s_error_log_tick) < 10000U))
    {
        return;
    }

    rt_kprintf("rs485: rx errors=%u crc=%u addr=%u\r\n",
               (unsigned int)hw, (unsigned int)s_crc_errors, (unsigned int)s_addr_errors);
    s_hw_errors_seen = hw;
    s_crc_errors_seen = s_crc_errors;
    s_addr_errors_seen = s_addr_errors;
    s_error_log_tick = now;
}

/**
* @brief  Modbus 线程入口
* @param  parameter 未使用
* @retval 无
*/
static void modbus_thread_entry(void *parameter)
{
    uint16_t len;
    uint16_t resp_len;

    (void)parameter;

    for (;;)
    {
        modbus_sync_config();
        modbus_step_calibration();
        modbus_report_errors();

        if (bsp_rs485_rx_count() == 0U)
        {
            rt_thread_mdelay(MODBUS_IDLE_POLL_MS);
            continue;
        }

        /* 最后一个字节后静默 ≥3.5 字符才认为一帧结束 */
        if ((rt_tick_t)(rt_tick_get() - bsp_rs485_last_rx_tick()) < s_gap_ticks)
        {
            rt_thread_mdelay(MODBUS_FRAME_POLL_MS);
            continue;
        }

        len = bsp_rs485_rx_read(s_req, (uint16_t)sizeof(s_req));
        resp_len = app_modbus_handle(s_req, len, s_resp);
        if (resp_len > 0U)
        {
            bsp_rs485_send(s_resp, resp_len);
        }
    }
}

/**
* @brief  初始化 Modbus 从站
* @retval RT_EOK / 线程创建失败码
*/
rt_err_t app_modbus_init(void)
{
    rt_err_t err;

    modbus_sync_config();

#if defined(DPS_MODBUS_SELFTEST) && (DPS_MODBUS_SELFTEST != 0)
    app_modbus_selftest();
#endif

    err = rt_thread_init(&s_modbus_thread, "modbus",
                         modbus_thread_entry, RT_NULL,
                         s_modbus_stack, sizeof(s_modbus_stack),
                         MODBUS_THREAD_PRIORITY, MODBUS_THREAD_TIMESLICE);
    if (err != RT_EOK)
    {
        rt_kprintf("!!! modbus: thread init failed %d\r\n", (int)err);
        return err;
    }

    rt_thread_startup(&s_modbus_thread);
    rt_kprintf("modbus: slave addr=%u baud=%u, %u regs (draft v0)\r\n",
               (unsigned int)s_slave_addr, (unsigned int)s_baud,
               (unsigned int)MODBUS_REG_COUNT);

    return RT_EOK;
}

#if defined(DPS_MODBUS_SELFTEST) && (DPS_MODBUS_SELFTEST != 0)
/*----------------------------------------协议引擎自检-----------------------------------------*/
/**
* @brief  组装一帧请求（自动追加 CRC）
* @param  buf 输出
* @param  pdu PDU（地址 + 功能码 + 数据）
* @param  len PDU 长度
* @retval uint16_t 帧长度
*/
static uint16_t modbus_selftest_build(uint8_t *buf, const uint8_t *pdu, uint16_t len)
{
    memcpy(buf, pdu, len);
    modbus_put_crc(buf, len);

    return (uint16_t)(len + 2U);
}

/**
* @brief  协议引擎自检
* @retval 无
* @note   只用只读与越界写用例，不修改参数、不写 Flash。
*/
void app_modbus_selftest(void)
{
    static const uint8_t read_version[] = { 0x01, 0x03, 0x00, 0x00, 0x00, 0x01 };
    static const uint8_t read_unmapped[] = { 0x01, 0x03, 0x0E, 0x00, 0x00, 0x01 };
    static const uint8_t write_bad_value[] = { 0x01, 0x06, 0x00, 0x1B, 0x00, 0x05 };
    static const uint8_t write_broadcast[] = { 0x00, 0x06, 0x00, 0x1B, 0x00, 0x05 };
    static const uint8_t write_multi_partial[] = { 0x01, 0x10, 0x00, 0x1A, 0x00, 0x02, 0x04,
                                                   0x00, 0x01, 0x07, 0xD0 };
    static const uint8_t cal_begin_args[] = { 0x01, 0x06, 0x02, 0x01, 0x00, 0x03 };
    static const uint8_t cal_begin_n[] = { 0x01, 0x06, 0x02, 0x02, 0x00, 0x02 };
    static const uint8_t cal_begin[] = { 0x01, 0x06, 0x02, 0x00, 0x00, 0x01 };
    static const uint8_t cal_fit_early[] = { 0x01, 0x06, 0x02, 0x03, 0x00, 0x0C };
    static const uint8_t cal_abort[] = { 0x01, 0x06, 0x02, 0x00, 0x00, 0x02 };
    uint8_t frame[APP_MODBUS_MAX_FRAME];
    uint8_t resp[APP_MODBUS_MAX_RESPONSE];
    uint16_t len;
    uint16_t resp_len;
    const dps_param_t *param = param_get();
    int32_t p9_before = param->user_dot;
    bool pass = true;

    s_slave_addr = 1U;

    /* 1. 读版本 */
    len = modbus_selftest_build(frame, read_version, sizeof(read_version));
    resp_len = app_modbus_handle(frame, len, resp);
    if ((resp_len != 7U) || (resp[2] != 2U) ||
        (((uint16_t)resp[3] << 8) | resp[4]) != APP_MODBUS_VERSION)
    {
        pass = false;
    }

    /* 2. 读未映射 → 填 0 */
    len = modbus_selftest_build(frame, read_unmapped, sizeof(read_unmapped));
    resp_len = app_modbus_handle(frame, len, resp);
    if ((resp_len != 7U) || (resp[3] != 0U) || (resp[4] != 0U))
    {
        pass = false;
    }

    /* 3. 越界写（user_dot 范围 0~4，写 5）→ 异常 03，参数不变 */
    len = modbus_selftest_build(frame, write_bad_value, sizeof(write_bad_value));
    resp_len = app_modbus_handle(frame, len, resp);
    if ((resp_len != 5U) || (resp[1] != 0x86U) || (resp[2] != MODBUS_EXC_ILLEGAL_VALUE) ||
        (param_get()->user_dot != p9_before))
    {
        pass = false;
    }

    /* 4. 广播非法写 → 不应答、参数不变 */
    len = modbus_selftest_build(frame, write_broadcast, sizeof(write_broadcast));
    if ((app_modbus_handle(frame, len, resp) != 0U) ||
        (param_get()->user_dot != p9_before))
    {
        pass = false;
    }

    /* 5. FC16 整段校验：第二个寄存器越界，整帧拒绝，第一个也不写 */
    len = modbus_selftest_build(frame, write_multi_partial, sizeof(write_multi_partial));
    resp_len = app_modbus_handle(frame, len, resp);
    if ((resp_len != 5U) || (resp[1] != 0x90U) || (resp[2] != MODBUS_EXC_ILLEGAL_VALUE) ||
        (param_get()->user_dot != p9_before))
    {
        pass = false;
    }

    /* 6. 坏 CRC → 不应答 */
    len = modbus_selftest_build(frame, read_version, sizeof(read_version));
    frame[len - 1U] ^= 0xFFU;
    if (app_modbus_handle(frame, len, resp) != 0U)
    {
        pass = false;
    }

    /* 7. 地址不符 → 不应答 */
    len = modbus_selftest_build(frame, read_version, sizeof(read_version));
    frame[0] = 2U;
    modbus_put_crc(frame, len - 2U);
    if (app_modbus_handle(frame, len, resp) != 0U)
    {
        pass = false;
    }

    /* 8. 标定：未录满直接拟合 → 异常 04；begin/abort 正常 */
    len = modbus_selftest_build(frame, cal_begin_args, sizeof(cal_begin_args));
    if ((app_modbus_handle(frame, len, resp) == 0U) || (resp[1] != 0x06U))
    {
        pass = false;
    }
    len = modbus_selftest_build(frame, cal_begin_n, sizeof(cal_begin_n));
    if ((app_modbus_handle(frame, len, resp) == 0U) || (resp[1] != 0x06U))
    {
        pass = false;
    }
    len = modbus_selftest_build(frame, cal_begin, sizeof(cal_begin));
    if ((app_modbus_handle(frame, len, resp) == 0U) || (resp[1] != 0x06U))
    {
        pass = false;
    }
    len = modbus_selftest_build(frame, cal_fit_early, sizeof(cal_fit_early));
    resp_len = app_modbus_handle(frame, len, resp);
    if ((resp_len != 5U) || (resp[2] != MODBUS_EXC_DEVICE_FAILURE))
    {
        pass = false;
    }
    len = modbus_selftest_build(frame, cal_abort, sizeof(cal_abort));
    if ((app_modbus_handle(frame, len, resp) == 0U) || (resp[1] != 0x06U))
    {
        pass = false;
    }

    rt_kprintf("modbus selftest: %s\r\n", pass ? "PASS" : "FAIL");
}
#endif /* DPS_MODBUS_SELFTEST */

#else /* DPS_USING_RS485 */

rt_err_t app_modbus_init(void)
{
    return RT_EOK;
}

uint16_t app_modbus_handle(const uint8_t *req, uint16_t len, uint8_t *resp)
{
    (void)req;
    (void)len;
    (void)resp;

    return 0U;
}

#endif /* DPS_USING_RS485 */
