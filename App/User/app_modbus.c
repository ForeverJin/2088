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
#include "../../Bootloader/Include/bl_layout.h"   /* BL_HANDSHAKE_ADDR / BL_HANDSHAKE_MAGIC（进 Bootloader 握手） */

#if DPS_USING_RS485

#if !DPS_USING_SENSOR_FIT
#error "DPS_USING_RS485=1 需要 DPS_USING_SENSOR_FIT=1：485 标定前端直接调用 app_cal（FIT=0 时整个模块为空）"
#endif

#if defined(DPS_MODBUS_SELFTEST) && (DPS_MODBUS_SELFTEST != 0) && DPS_USING_LOG
#error "DPS_MODBUS_SELFTEST=1 需要同时把 DPS_USING_LOG 设为 0：自检构建的 main 栈 640 B，避免与日志服务争 SRAM"
#endif

/*-------------------------------------------defines--------------------------------------------*/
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
    MB_SRC_ACT_BOOTLOADER,              /**< 动作：写 RAM 握手字并软复位，进 Bootloader 升级模式 */
    MB_SRC_ACT_RESET,                   /**< 动作：软复位，走正常启动流程回应用 */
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

/* 参数批量写的“联动”标志 */
#define MB_TOUCH_DPL                   (0x0001U)
#define MB_TOUCH_DPH                   (0x0002U)
#define MB_TOUCH_BSL                   (0x0004U)
#define MB_TOUCH_BSH                   (0x0008U)
#define MB_TOUCH_LIN                   (0x0010U)
#define MB_TOUCH_UDOT                  (0x0020U)
#define MB_TOUCH_FDOT                  (0x0040U)
#define MB_TOUCH_UNIT                  (0x0080U)
#define MB_TOUCH_FUNIT                 (0x0100U)
#define MB_TOUCH_PARAM                 (0x8000U)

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
    { 0x0022U, MB_ACC_W,  MB_SRC_ACT_BOOTLOADER,   0U, 0, 0, 0U },
    { 0x0023U, MB_ACC_W,  MB_SRC_ACT_RESET,        0U, 0, 0, 0U },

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

static uint8_t          s_req[APP_MODBUS_MAX_FRAME];
static uint8_t          s_resp[APP_MODBUS_MAX_RESPONSE];

static uint8_t  s_slave_addr = 0U;                      /* 0 = 未同步，init 时强制同步一次 */
static uint32_t s_baud = 0U;
static uint8_t  s_parity = 0xFFU;                       /* 0xFF = 未同步 */
static uint8_t  s_gap_ticks = 5U;
static bool     s_bootloader_pending = false;           /* 已应答“进入 Bootloader”，等应答发完再复位 */
static bool     s_reset_pending = false;                /* 已应答“软复位”，等应答发完再复位 */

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
    case MB_SRC_ACT_BOOTLOADER:
    case MB_SRC_ACT_RESET:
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
    {
        dps_param_t *stage;

        if (!sensor_calibration_valid(param_get()))
        {
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        if (app_cal_is_busy())
        {
            /* 标定期间零点会被标定结果清零，不在中途改写 */
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        /* 用测量线程维护的“未减零点压力”快照：本线程栈放不下曲面模型反解的浮点链 */
        if (sensor_get_last_pressure(&pressure) != SENSOR_OK)
        {
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        stage = param_stage_lock();
        stage->zero_offset_backup = stage->zero_offset;
        stage->zero_backup_valid = 1;
        stage->zero_offset = pressure;
        param_status = param_stage_commit();
        if (param_status != PARAM_OK)
        {
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        app_measure_reset();
        rt_kprintf("rs485: zero offset=%d\r\n", (int)pressure);
        return 0U;
    }

    case MB_SRC_ACT_FACTORY:
    {
        app_cal_owner_t owner = app_cal_active_owner();

        if (owner == APP_CAL_OWNER_HOST)
        {
            (void)app_cal_abort(APP_CAL_OWNER_HOST);
            s_cal_step = MODBUS_STEP_NONE;
            s_cal_state = MODBUS_CAL_IDLE;
            s_cal_fail = 0;
        }
        else if (app_cal_is_busy())
        {
            /* 面板正在 AdL~AdH/P97/P96 标定：不在 485 侧强行打断 */
            return MODBUS_EXC_DEVICE_FAILURE;
        }

        if (param_factory_reset() != PARAM_OK)
        {
            return MODBUS_EXC_DEVICE_FAILURE;
        }
        app_measure_reset();
        rt_kprintf("rs485: factory reset\r\n");
        return 0U;
    }

    case MB_SRC_ACT_BOOTLOADER:
    {
        /* 写 RAM 握手字（魔数 + 反码），等本帧应答发完后由 app_modbus_service() 软复位；
         * Bootloader 上电识别后清掉它并进升级模式（见 bl_layout.h / bl_proto.h 文档） */
        volatile uint32_t *hs = (volatile uint32_t *)BL_HANDSHAKE_ADDR;
        rt_base_t level = rt_hw_interrupt_disable();

        hs[0] = BL_HANDSHAKE_MAGIC;
        hs[1] = (uint32_t)(~BL_HANDSHAKE_MAGIC);
        rt_hw_interrupt_enable(level);

        s_bootloader_pending = true;
        rt_kprintf("rs485: enter bootloader\r\n");
        return 0U;
    }

    case MB_SRC_ACT_RESET:
        /* 不写握手字：Bootloader 见软复位但无魔数，校验启动记录通过后直接回应用 */
        s_reset_pending = true;
        rt_kprintf("rs485: soft reset\r\n");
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
* @brief  寄存器是否为持久化参数
* @param  source 寄存器来源
* @retval true=参数寄存器
*/
static bool modbus_is_param_source(uint8_t source)
{
    return ((source == MB_SRC_PARAM) || (source == MB_SRC_ZERO_OFFSET) ||
            (source == MB_SRC_PRESSURE_PARAM));
}

/**
* @brief  参数写入是否会影响正在进行的标定
* @param  reg 寄存器描述
* @retval true=标定期间应拒绝写入
* @note   量程/校正点数/放大倍数/修正系数等参与标定与测量换算；
*         标定会话（含菜单 AdL~AdH/P97/P96、485 标定）进行中拒绝 485 改写。
*/
static bool modbus_is_cal_sensitive(const mb_reg_t *reg)
{
    if (reg->source == MB_SRC_ZERO_OFFSET)
    {
        return true;
    }
    if (reg->source == MB_SRC_PRESSURE_PARAM)
    {
        return true;
    }
    if (reg->source == MB_SRC_PARAM)
    {
        return ((reg->offset == (uint16_t)offsetof(dps_param_t, pga)) ||
                (reg->offset == (uint16_t)offsetof(dps_param_t, cal_point_count)) ||
                (reg->offset == (uint16_t)offsetof(dps_param_t, coeff_x10000)) ||
                (reg->offset == (uint16_t)offsetof(dps_param_t, zero_suppress)));
    }

    return false;
}

/**
* @brief  参数寄存器对应的联动标志
* @param  reg 寄存器描述
* @retval uint16_t MB_TOUCH_* 位
*/
static uint16_t modbus_touch_flags(const mb_reg_t *reg)
{
    uint16_t flags = 0U;

    if (!modbus_is_param_source(reg->source))
    {
        return 0U;
    }

    flags |= MB_TOUCH_PARAM;

    if (reg->source == MB_SRC_PRESSURE_PARAM)
    {
        if (reg->offset == (uint16_t)offsetof(dps_param_t, range_low))
        {
            flags |= MB_TOUCH_DPL;
        }
        else if (reg->offset == (uint16_t)offsetof(dps_param_t, range_high))
        {
            flags |= MB_TOUCH_DPH;
        }
        else if (reg->offset == (uint16_t)offsetof(dps_param_t, range_out_low))
        {
            flags |= MB_TOUCH_BSL;
        }
        else if (reg->offset == (uint16_t)offsetof(dps_param_t, range_out_high))
        {
            flags |= MB_TOUCH_BSH;
        }
        else
        {
            /* oFS 无联动 */
        }
    }
    else if (reg->source == MB_SRC_PARAM)
    {
        switch (reg->offset)
        {
        case (uint16_t)offsetof(dps_param_t, cal_point_count): flags |= MB_TOUCH_LIN;  break;
        case (uint16_t)offsetof(dps_param_t, user_dot):        flags |= MB_TOUCH_UDOT; break;
        case (uint16_t)offsetof(dps_param_t, factory_dot):     flags |= MB_TOUCH_FDOT; break;
        case (uint16_t)offsetof(dps_param_t, user_unit):       flags |= MB_TOUCH_UNIT; break;
        case (uint16_t)offsetof(dps_param_t, factory_unit):    flags |= MB_TOUCH_FUNIT; break;
        default: break;
        }
    }
    else
    {
        /* 零点补偿无联动 */
    }

    return flags;
}

/**
* @brief  把参数寄存器写入指定参数结构体（暂存区候选）
* @param  p     候选参数（不能是全局 s_param）
* @param  reg   寄存器描述
* @param  value 原始 16 位值
* @retval 无
*/
static void modbus_store_param(dps_param_t *p, const mb_reg_t *reg, uint16_t value)
{
    int32_t v = (int32_t)(int16_t)value;

    switch (reg->source)
    {
    case MB_SRC_PARAM:
        *(int32_t *)((uint8_t *)p + reg->offset) = v;
        break;

    case MB_SRC_ZERO_OFFSET:
        /* 485 按 0.01 MPa 写，参数内部是 kPa */
        p->zero_offset = modbus_centi_mpa_to_kpa(v);
        break;

    case MB_SRC_PRESSURE_PARAM:
        *(int32_t *)((uint8_t *)p + reg->offset) = modbus_centi_mpa_to_kpa(v);
        break;

    default:
        break;
    }
}

/**
* @brief  把非参数、非动作寄存器写入本线程本地状态（485 标定前端设置）
* @param  reg   寄存器描述
* @param  value 原始 16 位值
* @retval 无
*/
static void modbus_store_local(const mb_reg_t *reg, uint16_t value)
{
    int32_t v = (int32_t)(int16_t)value;

    switch (reg->source)
    {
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
* @brief  参数批量修改后的联动、归一化与校验
* @param  p     候选参数（暂存区）
* @param  touch MB_TOUCH_* 组合
* @retval true=合法可提交
* @note   dPL/dPH 修改且本帧未显式写 bSL/bSH 时自动跟随；改 LIn/dPL/dPH 时
*         按量程重算校正点（与菜单行为一致）；显式写的 dot 超过动态上限拒绝，
*         未显式改的 dot 由 param_normalize() 收紧。
*/
static bool modbus_param_finalize(dps_param_t *p, uint16_t touch)
{
    if ((touch & (MB_TOUCH_DPL | MB_TOUCH_DPH)) != 0U)
    {
        if ((touch & (MB_TOUCH_BSL | MB_TOUCH_BSH)) == 0U)
        {
            p->range_out_low = p->range_low;
            p->range_out_high = p->range_high;
        }
    }
    if ((touch & (MB_TOUCH_DPL | MB_TOUCH_DPH | MB_TOUCH_LIN)) != 0U)
    {
        param_recalc_cal_points(p);
    }
    if (((touch & MB_TOUCH_UDOT) != 0U) &&
        (p->user_dot > (int32_t)app_measure_dot_limit(p->user_unit, p->range_low, p->range_high)))
    {
        return false;
    }
    if (((touch & MB_TOUCH_FDOT) != 0U) &&
        (p->factory_dot > (int32_t)app_measure_dot_limit(p->factory_unit, p->range_low, p->range_high)))
    {
        return false;
    }

    (void)param_normalize(p);

    return param_validate(p);
}

/**
* @brief  是否是动作寄存器
* @param  reg 寄存器描述
* @retval true=动作
*/
static bool modbus_is_action(const mb_reg_t *reg)
{
    return ((reg->source == MB_SRC_ACT_ZERO) || (reg->source == MB_SRC_ACT_FACTORY) ||
            (reg->source == MB_SRC_ACT_BOOTLOADER) || (reg->source == MB_SRC_ACT_RESET) ||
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
* @brief  本帧参数写入是否被标定会话阻止
* @param  start 起始寄存器地址
* @param  qty   寄存器个数
* @retval true=含标定相关参数且当前处于标定中
*/
static bool modbus_params_blocked(uint16_t start, uint16_t qty)
{
    uint16_t i;

    if (!app_cal_is_busy())
    {
        return false;
    }
    for (i = 0U; i < qty; i++)
    {
        const mb_reg_t *reg = modbus_find((uint16_t)(start + i));

        if ((reg != RT_NULL) && modbus_is_param_source(reg->source) &&
            modbus_is_cal_sensitive(reg))
        {
            return true;
        }
    }

    return false;
}

/**
* @brief  写单个寄存器（FC06），参数写入为事务式：校验并落盘成功才生效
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
    dps_param_t *stage;
    param_status_t pstatus;
    uint16_t touch;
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
    else if (modbus_is_param_source(reg->source))
    {
        if (modbus_params_blocked(addr, 1U))
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_SINGLE, MODBUS_EXC_DEVICE_FAILURE, resp);
        }

        stage = param_stage_lock();
        if (modbus_params_blocked(addr, 1U))
        {
            param_stage_cancel();
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_SINGLE, MODBUS_EXC_DEVICE_FAILURE, resp);
        }
        modbus_store_param(stage, reg, value);
        touch = modbus_touch_flags(reg);
        if (!modbus_param_finalize(stage, touch))
        {
            param_stage_cancel();
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_SINGLE, MODBUS_EXC_ILLEGAL_VALUE, resp);
        }
        pstatus = param_stage_commit();
        if (pstatus != PARAM_OK)
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_SINGLE, MODBUS_EXC_DEVICE_FAILURE, resp);
        }
    }
    else
    {
        level = rt_hw_interrupt_disable();
        modbus_store_local(reg, value);
        rt_hw_interrupt_enable(level);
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
* @brief  写多个寄存器（FC16）：整帧校验、参数整帧事务提交、一帧只落盘一次
* @param  req       请求帧
* @param  len       请求长度
* @param  broadcast 广播帧（只执行不应答）
* @param  resp      应答缓冲
* @retval uint16_t 应答长度
* @note   动作寄存器（零点/恢复出厂/485 标定控制）只允许 FC06，FC16 含动作整帧
*         以异常 03 拒绝，避免同一帧里参数与动作部分生效。
*/
static uint16_t modbus_write_multiple(const uint8_t *req, uint16_t len, bool broadcast, uint8_t *resp)
{
    uint16_t start = (uint16_t)(((uint16_t)req[2] << 8) | req[3]);
    uint16_t qty = (uint16_t)(((uint16_t)req[4] << 8) | req[5]);
    uint8_t byte_count = req[6];
    const mb_reg_t *reg;
    uint16_t i;
    uint16_t value;
    uint16_t touch = 0U;
    bool has_param = false;
    bool has_local = false;
    dps_param_t *stage;
    param_status_t pstatus;
    rt_base_t level;

    if ((qty == 0U) || (qty > APP_MODBUS_MAX_READ_REGS) ||
        (byte_count != (uint8_t)(qty * 2U)) || (len != (uint16_t)(9U + byte_count)))
    {
        return broadcast ? 0U
                         : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_ILLEGAL_VALUE, resp);
    }

    /* 第一遍：整段校验（地址、可写、取值、不含动作），任一不合规整帧拒绝 */
    for (i = 0U; i < qty; i++)
    {
        value = (uint16_t)(((uint16_t)req[7U + (i * 2U)] << 8) | req[8U + (i * 2U)]);

        reg = modbus_find((uint16_t)(start + i));
        if ((reg == RT_NULL) || ((reg->access & MB_ACC_W) == 0U))
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_ILLEGAL_ADDRESS, resp);
        }
        if (modbus_is_action(reg))
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_ILLEGAL_VALUE, resp);
        }
        if (!modbus_value_ok(reg, value))
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_ILLEGAL_VALUE, resp);
        }
    }

    for (i = 0U; i < qty; i++)
    {
        reg = modbus_find((uint16_t)(start + i));
        if (modbus_is_param_source(reg->source))
        {
            has_param = true;
            touch |= modbus_touch_flags(reg);
        }
        else
        {
            has_local = true;
        }
    }

    if (has_param)
    {
        if (modbus_params_blocked(start, qty))
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_DEVICE_FAILURE, resp);
        }

        stage = param_stage_lock();
        if (modbus_params_blocked(start, qty))
        {
            param_stage_cancel();
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_DEVICE_FAILURE, resp);
        }
        for (i = 0U; i < qty; i++)
        {
            value = (uint16_t)(((uint16_t)req[7U + (i * 2U)] << 8) | req[8U + (i * 2U)]);
            reg = modbus_find((uint16_t)(start + i));
            if (modbus_is_param_source(reg->source))
            {
                modbus_store_param(stage, reg, value);
            }
        }
        if (!modbus_param_finalize(stage, touch))
        {
            param_stage_cancel();
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_ILLEGAL_VALUE, resp);
        }
        pstatus = param_stage_commit();
        if (pstatus != PARAM_OK)
        {
            return broadcast ? 0U
                             : modbus_exception(req[0], MODBUS_FC_WRITE_MULTIPLE, MODBUS_EXC_DEVICE_FAILURE, resp);
        }
    }

    /* 参数已提交后再改本地标定前端设置（M/N/TI/PI） */
    if (has_local)
    {
        level = rt_hw_interrupt_disable();
        for (i = 0U; i < qty; i++)
        {
            value = (uint16_t)(((uint16_t)req[7U + (i * 2U)] << 8) | req[8U + (i * 2U)]);
            reg = modbus_find((uint16_t)(start + i));
            if (!modbus_is_param_source(reg->source))
            {
                modbus_store_local(reg, value);
            }
        }
        rt_hw_interrupt_enable(level);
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
* @brief  执行一轮 Modbus 从站服务：同步配置、推进标定、检查并处理一帧请求
* @retval 距下一轮的等待毫秒数；0 表示可以立即继续
* @note   DPS_USING_RS485=0 时整个模块为空，main.c 的 485 线程只做周期延时。
*/
rt_uint32_t app_modbus_service(void)
{
    uint16_t len;
    uint16_t resp_len;

    modbus_sync_config();
    modbus_step_calibration();
    modbus_report_errors();

    if (bsp_rs485_rx_count() == 0U)
    {
        return MODBUS_IDLE_POLL_MS;
    }

    /* 最后一个字节后静默 ≥3.5 字符才认为一帧结束 */
    if ((rt_tick_t)(rt_tick_get() - bsp_rs485_last_rx_tick()) < s_gap_ticks)
    {
        return MODBUS_FRAME_POLL_MS;
    }

    len = bsp_rs485_rx_read(s_req, (uint16_t)sizeof(s_req));
    resp_len = app_modbus_handle(s_req, len, s_resp);
    if (resp_len > 0U)
    {
        bsp_rs485_send(s_resp, resp_len);
    }

    if (s_bootloader_pending)
    {
        s_bootloader_pending = false;
        rt_thread_mdelay(20);               /* 应答帧已发完（TC），再给主机一点接收余量 */
        __DSB();
        NVIC_SystemReset();                 /* Bootloader 识别握手字 → 升级模式 */
    }
    else if (s_reset_pending)
    {
        s_reset_pending = false;
        rt_thread_mdelay(20);               /* 应答帧已发完（TC），再给主机一点接收余量 */
        __DSB();
        NVIC_SystemReset();                 /* 无握手字：Bootloader 校验记录 → 回应用 */
    }

    return 0U;
}

/**
* @brief  初始化 Modbus 从站
*/
void app_modbus_init(void)
{
    modbus_sync_config();

#if defined(DPS_MODBUS_SELFTEST) && (DPS_MODBUS_SELFTEST != 0)
    app_modbus_selftest();
#endif

    rt_kprintf("modbus: slave addr=%u baud=%u, %u regs (draft v0)\r\n",
               (unsigned int)s_slave_addr, (unsigned int)s_baud,
               (unsigned int)MODBUS_REG_COUNT);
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
    static const uint8_t write_multi_action[] = { 0x01, 0x10, 0x00, 0x20, 0x00, 0x01, 0x02,
                                                  0x5A, 0xA5 };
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

    /* 5b. FC16 含动作寄存器 → 异常 03（动作只允许 FC06） */
    len = modbus_selftest_build(frame, write_multi_action, sizeof(write_multi_action));
    resp_len = app_modbus_handle(frame, len, resp);
    if ((resp_len != 5U) || (resp[1] != 0x90U) || (resp[2] != MODBUS_EXC_ILLEGAL_VALUE))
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

void app_modbus_init(void)
{
}

rt_uint32_t app_modbus_service(void)
{
    return 5U;
}

uint16_t app_modbus_handle(const uint8_t *req, uint16_t len, uint8_t *resp)
{
    (void)req;
    (void)len;
    (void)resp;

    return 0U;
}

#endif /* DPS_USING_RS485 */
