/************************************************************************************************/
/**
* @file               jhm1400.c
* @author             2088 Project
* @brief              JHM1400F 24 位桥式传感器信号调理 ADC 硬件 SPI1 驱动实现。
*
*                     命令流程照 SDK 例程 jhm.c（读原始值 / 读校准值两个工程），物理层使用
*                     CIU32F032 的硬件 SPI1；具体引脚尚未确定，见 dps_board.h 的占位宏：
*                       CSB  = 普通 GPIO 软件片选（低有效）
*                       SCK  = SPI1_SCK
*                       MISO = SPI1_MISO（JHM SDO）
*                       MOSI = SPI1_MOSI（JHM SDI）
*                       SDK SSC_Transmit  -> jhm1400_spi_write_cmd()
*                       SDK SSC_Receive   -> jhm1400_spi_read_frame()
*                       SDK check_jhm_status -> jhm1400_wait_ready()
*                       SDK 模式切换（NOR/CMD）-> jhm1400_wait_cmd()
*
**************************************************************************************************
* @attention
* 1. 除 NOP(0xFA) 外，每条命令固定 3 字节：命令 + 2 个数据字节。命令执行后用 NOP 读回：
*    - 0xAD -> status + 24 位原始电桥（4 字节）
*    - 0xAC -> status + 20 位电桥 + 20 位温度（6 字节）
* 2. CSB 为普通 GPIO 推挽输出，空闲高；命令帧/读帧分别拉低，帧间等待 SPI BUSY 清零。
* 3. 等待一律 rt_thread_mdelay()，不裸自旋；SPI 单字节收发是硬件决定的有界短等待，
*    与 display_st7567.c 的写法一致。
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
#include "rtconfig.h"
#include "jhm1400.h"

#if DPS_SENSOR_JHM1400F

/*-------------------------------------------defines--------------------------------------------*/
/* 命令发出后先等一小段，确保芯片已把 BUSY 拉起来（SDK 例程用 HAL_Delay(5)；
 * 数据手册 tWUP2 ≤ 2 ms） */
#define JHM1400_CMD_SETTLE_MS           (5U)

#if JHM1400_AFE_CFG_WRITE && DPS_JHM1400_USE_CAL
#error "JHM1400: AFE config writes invalidate OTP calibration; set JHM1400_AFE_CFG_WRITE=0 when DPS_JHM1400_USE_CAL=1"
#endif

#if (JHM1400_WORK_MODE != JHM1400_MODE_NOR) && \
    (JHM1400_WORK_MODE != JHM1400_MODE_CMD) && \
    (JHM1400_WORK_MODE != JHM1400_MODE_CYC)
#error "JHM1400_WORK_MODE must be JHM1400_MODE_NOR, JHM1400_MODE_CMD or JHM1400_MODE_CYC"
#endif

#if (JHM1400_CYC_TM_RATE > 7U) || (JHM1400_CYC_MEAS_CYC > 7U) || (JHM1400_CYC_IIR_CO > 7U)
#error "JHM1400 CYC config macros must be in 0..7"
#endif

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  写 CSB（低有效）
* @param  active true=选中（拉低）
* @retval 无
*/
static void jhm1400_csb_write(bool active)
{
    if (active)
    {
        std_gpio_reset_pin(DPS_JHM1400_CSB_PORT, DPS_JHM1400_CSB_PIN);
    }
    else
    {
        std_gpio_set_pin(DPS_JHM1400_CSB_PORT, DPS_JHM1400_CSB_PIN);
    }
}

/**
* @brief  全双工收发一个字节（等待发送空/接收非空）
* @param  tx 待发送字节
* @retval 同时接收到的字节
* @note   与 display_st7567.c 的硬件 SPI 写法一致：写 DR 后等 RXFNE 再读，避免 OVR。
*/
static uint8_t jhm1400_spi_transfer_byte(uint8_t tx)
{
    while (!std_spi_get_flag(DPS_JHM1400_SPI, SPI_FLAG_TXFE))
    {
    }

    std_spi_write_data(DPS_JHM1400_SPI, tx);

    while (!std_spi_get_flag(DPS_JHM1400_SPI, SPI_FLAG_RXFNE))
    {
    }

    return std_spi_read_data(DPS_JHM1400_SPI);
}

/**
* @brief  配置硬件 SPI1（模式 0、主机、8 bit、MSB first）与 CSB
* @retval 无
* @note   CSB 为普通 GPIO 推挽；SCK/MISO/MOSI 为 SPI1 AF。具体端口/引脚见 dps_board.h。
*         不使用硬件 NSS：CSB 由软件控制，SPI 内部 NSS 置高避免主机模式冲突。
*/
static void jhm1400_spi_init(void)
{
    std_gpio_init_t gpio_init;
    std_spi_init_t  spi_init;

    std_rcc_gpio_clk_enable(DPS_JHM1400_GPIO_CLK);

    /* CSB：先写高再切推挽输出，空闲不选中 */
    std_gpio_set_pin(DPS_JHM1400_CSB_PORT, DPS_JHM1400_CSB_PIN);
    std_gpio_struct_init(&gpio_init);
    gpio_init.pin = DPS_JHM1400_CSB_PIN;
    gpio_init.mode = GPIO_MODE_OUTPUT;
    gpio_init.pull = GPIO_NOPULL;
    gpio_init.output_type = GPIO_OUTPUT_PUSHPULL;
    std_gpio_init(DPS_JHM1400_CSB_PORT, &gpio_init);

    /* SCK/MISO/MOSI：SPI1 复用推挽 */
    std_gpio_struct_init(&gpio_init);
    gpio_init.mode = GPIO_MODE_ALTERNATE;
    gpio_init.pull = GPIO_NOPULL;
    gpio_init.output_type = GPIO_OUTPUT_PUSHPULL;
    gpio_init.alternate = DPS_JHM1400_SPI_AF;

    gpio_init.pin = DPS_JHM1400_MISO_PIN;
    std_gpio_init(DPS_JHM1400_MISO_PORT, &gpio_init);

    gpio_init.pin = DPS_JHM1400_MOSI_PIN;
    std_gpio_init(DPS_JHM1400_MOSI_PORT, &gpio_init);

    /* SCK 开内部上拉：空闲态更稳定 */
    gpio_init.pin = DPS_JHM1400_SCK_PIN;
    gpio_init.pull = GPIO_PULLUP;
    std_gpio_init(DPS_JHM1400_SCK_PORT, &gpio_init);

    /* SPI1：主机、8 bit、MSB first、模式 0（与 JHM OTP 默认 CPOL/CPHA=0/0 一致） */
    std_rcc_apb2_clk_enable(DPS_JHM1400_SPI_CLK);
    std_spi_disable(DPS_JHM1400_SPI);
    std_spi_struct_init(&spi_init);
    spi_init.mode = SPI_MODE_MASTER;
    spi_init.baud_rate_prescaler = DPS_JHM1400_SPI_PRESCALER;
    spi_init.clk_polarity = DPS_JHM1400_SPI_POLARITY;
    spi_init.clk_phase = DPS_JHM1400_SPI_PHASE;
    spi_init.bitorder = SPI_FIRSTBIT_MSB;
    std_spi_init(DPS_JHM1400_SPI, &spi_init);

    std_spi_nss_output_enable(DPS_JHM1400_SPI);
    std_spi_clear_flag(DPS_JHM1400_SPI, (SPI_CLEAR_FLAG_OVR | SPI_CLEAR_FLAG_MMF));
    std_spi_enable(DPS_JHM1400_SPI);
    /* 硬件 NSS 输出必须为低：本芯片 SPI 主机在 NSSO=1（高）时视为未选中，不产生时钟，
     * RXFNE 永不置位（实测 CR2=1 时 ISR=0、传输卡死；CR2=0 时 ISR=TXFE|RXFNE）。
     * 必须在 SPE=1 之后写：SPE=0 时对 CR2.NSSO 的写被忽略（实测写 0 读回仍为 1）。
     * 真正的片选是 GPIO CSB（PA4），NSS 引脚并未配成 AF，这里只影响内部 NSS 判定。 */
    std_spi_set_nss_output(DPS_JHM1400_SPI, SPI_NSS_OUTPUT_LOW);
}

/**
* @brief  写一条命令（对应 SDK 的 SSC_Transmit）：固定 3 字节，命令 + 数据高/低
* @param  cmd    命令字
* @param  data16 16 位数据（无数据命令填 0）
* @retval JHM1400_OK
* @note   命令帧期间 CSB 拉低，发送完等 SPI BUSY 清零再释放。
*/
static jhm1400_status_t jhm1400_spi_write_cmd(uint8_t cmd, uint16_t data16)
{
    uint8_t tx[3];

    tx[0] = cmd;
    tx[1] = (uint8_t)(data16 >> 8);
    tx[2] = (uint8_t)(data16 & 0x00FFU);

    jhm1400_csb_write(true);
    (void)jhm1400_spi_transfer_byte(tx[0]);
    (void)jhm1400_spi_transfer_byte(tx[1]);
    (void)jhm1400_spi_transfer_byte(tx[2]);

    while (std_spi_get_flag(DPS_JHM1400_SPI, SPI_FLAG_BUSY))
    {
    }

    jhm1400_csb_write(false);

    return JHM1400_OK;
}

/**
* @brief  读一帧（对应 SDK 的 SSC_Receive）：先发 NOP，首字节 status，随后按命令返回数据
* @param  buf 输出缓冲
* @param  len 帧长度（含 status）
* @retval JHM1400_OK / JHM1400_ERR_PARAM
* @note   NOP 0xFA 在第一个字节时钟期间返回 status；后续字节发 0x00 读出数据。
*/
static jhm1400_status_t jhm1400_spi_read_frame(uint8_t *buf, uint16_t len)
{
    uint16_t i;

    if ((buf == RT_NULL) || (len == 0U))
    {
        return JHM1400_ERR_PARAM;
    }

    jhm1400_csb_write(true);
    buf[0] = jhm1400_spi_transfer_byte(JHM1400_CMD_NOP);

    for (i = 1U; i < len; i++)
    {
        buf[i] = jhm1400_spi_transfer_byte(0x00U);
    }

    while (std_spi_get_flag(DPS_JHM1400_SPI, SPI_FLAG_BUSY))
    {
    }

    jhm1400_csb_write(false);

    return JHM1400_OK;
}

/**
* @brief  读状态字
* @param  status 输出：状态字节
* @retval JHM1400_OK / JHM1400_ERR_PARAM
*/
static jhm1400_status_t jhm1400_read_status(uint8_t *status)
{
    return jhm1400_spi_read_frame(status, 1U);
}

/**
* @brief  等待 BUSY 清零（对应 SDK check_jhm_status）
* @param  timeout_ms 等待上限，ms；0=只查询一次
* @retval JHM1400_OK / JHM1400_ERR_TIMEOUT / JHM1400_ERR_COMM
* @note   1 ms 轮询一次，用 rt_thread_mdelay 让出 CPU；超时保留，避免传感器失效时
*         idle 继续喂狗导致 IWDG 无法复位。status=0xFF（MISO 浮空/器件无响应）
*         直接判通信异常，避免无谓等满超时。
*/
static jhm1400_status_t jhm1400_wait_ready(uint32_t timeout_ms)
{
    rt_tick_t deadline;
    uint8_t status;
    jhm1400_status_t st;

    st = jhm1400_read_status(&status);
    if (st != JHM1400_OK)
    {
        return st;
    }

    if ((status == 0xFFU) && (timeout_ms != 0U))
    {
        return JHM1400_ERR_COMM;
    }

    if ((status & JHM1400_STATUS_BUSY) == 0U)
    {
        return JHM1400_OK;
    }

    if (timeout_ms == 0U)
    {
        return JHM1400_ERR_TIMEOUT;
    }

    deadline = rt_tick_get() + rt_tick_from_millisecond((rt_int32_t)timeout_ms);

    while (1)
    {
        rt_int32_t remain = (rt_int32_t)(deadline - rt_tick_get());

        if (remain <= 0)
        {
            return JHM1400_ERR_TIMEOUT;
        }

        rt_thread_mdelay(1);

        st = jhm1400_read_status(&status);
        if (st != JHM1400_OK)
        {
            return st;
        }

        if ((status & JHM1400_STATUS_BUSY) == 0U)
        {
            return JHM1400_OK;
        }
    }
}

/**
* @brief  判断状态字中的工作模式是否与期望模式匹配
* @param  status 状态字节
* @param  mode   JHM1400_MODE_NOR / CMD / CYC
* @retval true=模式匹配
*/
static bool jhm1400_mode_matches(uint8_t status, uint8_t mode)
{
    uint8_t mode_bits = (uint8_t)(status & JHM1400_STATUS_MODE_MASK);

    if (mode == JHM1400_MODE_NOR)
    {
        return (mode_bits == JHM1400_STATUS_MODE_NOR);
    }
    if (mode == JHM1400_MODE_CYC)
    {
        return (mode_bits == JHM1400_STATUS_MODE_CYC);
    }
    if (mode == JHM1400_MODE_CMD)
    {
        /* CMD 模式 bit[6:5]=1x，bit6 为 1 */
        return ((mode_bits & JHM1400_STATUS_MODE_CMD) != 0U);
    }
    return false;
}

/**
* @brief  等待芯片进入指定工作模式且空闲
* @param  mode       期望工作模式
* @param  timeout_ms 等待上限，ms
* @retval JHM1400_OK / JHM1400_ERR_TIMEOUT / JHM1400_ERR_COMM
* @note   数据手册 5.2：模式切换命令会延时至当前测量周期结束；CYC 最慢 1024 ms，
*         2 s 上限足够。
*/
static jhm1400_status_t jhm1400_wait_mode(uint8_t mode, uint32_t timeout_ms)
{
    rt_tick_t deadline;
    uint8_t status;
    jhm1400_status_t st;

    st = jhm1400_read_status(&status);
    if (st != JHM1400_OK)
    {
        return st;
    }

    if ((status == 0xFFU) && (timeout_ms != 0U))
    {
        return JHM1400_ERR_COMM;
    }

    if (jhm1400_mode_matches(status, mode) && ((status & JHM1400_STATUS_BUSY) == 0U))
    {
        return JHM1400_OK;
    }

    deadline = rt_tick_get() + rt_tick_from_millisecond((rt_int32_t)timeout_ms);

    while (1)
    {
        rt_int32_t remain = (rt_int32_t)(deadline - rt_tick_get());

        if (remain <= 0)
        {
            return JHM1400_ERR_TIMEOUT;
        }

        rt_thread_mdelay(1);

        st = jhm1400_read_status(&status);
        if (st != JHM1400_OK)
        {
            return st;
        }

        if (jhm1400_mode_matches(status, mode) && ((status & JHM1400_STATUS_BUSY) == 0U))
        {
            return JHM1400_OK;
        }
    }
}

#if JHM1400_WORK_MODE == JHM1400_MODE_CYC
/**
* @brief  等待一次新的转换完成（CYC 模式专用）
* @param  timeout_ms 等待上限，ms；0 表示不等待直接读当前缓冲区
* @retval JHM1400_OK / JHM1400_ERR_TIMEOUT / JHM1400_ERR_COMM
* @note   CYC 模式下芯片自动周期测量：若调用时正在测量则等它结束；若处于周期间空闲，
*         先等下一次 BUSY 拉高，再等 BUSY 清零，确保读到的是新转换结果而不是旧值。
*/
static jhm1400_status_t jhm1400_wait_new_conversion(uint32_t timeout_ms)
{
    rt_tick_t deadline;
    uint8_t status;
    jhm1400_status_t st;
    bool seen_busy = false;

    if (timeout_ms == 0U)
    {
        return JHM1400_OK;
    }

    deadline = rt_tick_get() + rt_tick_from_millisecond((rt_int32_t)timeout_ms);

    while (1)
    {
        st = jhm1400_read_status(&status);
        if (st != JHM1400_OK)
        {
            return st;
        }
        if (status == 0xFFU)
        {
            return JHM1400_ERR_COMM;
        }

        if ((status & JHM1400_STATUS_BUSY) != 0U)
        {
            seen_busy = true;
        }
        else if (seen_busy)
        {
            return JHM1400_OK;
        }

        if ((rt_int32_t)(deadline - rt_tick_get()) <= 0)
        {
            return JHM1400_ERR_TIMEOUT;
        }

        rt_thread_mdelay(1);
    }
}
#endif

/**
* @brief  初始化 JHM1400F：配置 SPI1、切换工作模式、设置 OSR/AFE、丢弃首帧
* @param  timeout_ms 每步等待上限，ms；0 时用 JHM1400_INIT_TIMEOUT_MS
* @retval JHM1400_OK / JHM1400_ERR_COMM / JHM1400_ERR_TIMEOUT
* @note   工作模式由 dps_board.h 的 JHM1400_WORK_MODE 编译期选择（NOR/CMD/CYC）。
*         流程：切模式 → （校准/CYC）写 SYS_CFG → 0xAC 写 OSR → AFE_CFG1/2
*         → （CYC）把测量命令设为最后一条命令 → 丢弃首帧。
*/
jhm1400_status_t jhm1400_init(uint32_t timeout_ms)
{
    jhm1400_status_t st;
    uint8_t osr;
    uint8_t i;
    int32_t discard;
#if DPS_JHM1400_USE_CAL || (JHM1400_WORK_MODE == JHM1400_MODE_CYC)
    uint16_t sys_cfg = 0U;
#endif

    if (timeout_ms == 0U)
    {
        timeout_ms = JHM1400_INIT_TIMEOUT_MS;
    }

    jhm1400_spi_init();
    rt_thread_mdelay(1);                    /* tSTA1 ≤ 1 ms；保留给刚上电的板子 */

    /* 1. 切换工作模式（宏选择，编译期确定）。
     * CYC 模式下芯片会自动周期执行最后命令，先留在 NOR 把寄存器配完，最后再切 CYC。 */
#if JHM1400_WORK_MODE == JHM1400_MODE_NOR
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_START_NOR, 0U);
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_mode(JHM1400_MODE_NOR, timeout_ms);
#elif JHM1400_WORK_MODE == JHM1400_MODE_CYC
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_START_NOR, 0U);
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_mode(JHM1400_MODE_NOR, timeout_ms);
#else
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_START_CMD, 0U);
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_mode(JHM1400_MODE_CMD, timeout_ms);
#endif
    if (st != JHM1400_OK)
    {
        return st;
    }

#if DPS_JHM1400_USE_CAL || (JHM1400_WORK_MODE == JHM1400_MODE_CYC)
    /* 2. SYS_CFG：校准使能（校准模式）与 CYC 周期/IIR 参数 */
    sys_cfg = 0U;
#if DPS_JHM1400_USE_CAL
    sys_cfg |= JHM1400_SYS_CFG_CAL_EN;
#endif
#if JHM1400_WORK_MODE == JHM1400_MODE_CYC
    sys_cfg |= JHM1400_SYS_CFG_POWERON_EN;
    sys_cfg |= (uint16_t)(((uint16_t)(JHM1400_CYC_TM_RATE & 0x07U) << 6) |
                          ((uint16_t)(JHM1400_CYC_MEAS_CYC & 0x07U) << 3) |
                          (uint16_t)(JHM1400_CYC_IIR_CO & 0x07U));
#endif
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_SET_REG_SYS_CFG, sys_cfg);
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_ready(timeout_ms);
    if (st != JHM1400_OK)
    {
        return st;
    }
#endif

    /* 3. 写 OSR 并触发一次电桥+温度测量（SDK: CMD_SET_OSR = 0xAC）
     *    Data0 = OSR_T[2:0] << 4 | OSR_P[2:0]，Data1 = 0 */
    osr = (uint8_t)(((JHM1400_OSR_T & 0x07U) << 4) | (JHM1400_OSR_P & 0x07U));
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_BT_MEAS, (uint16_t)((uint16_t)osr << 8));
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_ready(timeout_ms);
    if (st != JHM1400_OK)
    {
        return st;
    }

#if !DPS_JHM1400_USE_CAL
#if JHM1400_AFE_CFG_WRITE
    /* 4. 原始模式按 SDK 写 AFE_CFG1/2（示例值，需按实际传感器复核） */
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_SET_REG_AFE_CFG1, JHM1400_AFE_CFG1);
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_ready(timeout_ms);
    if (st != JHM1400_OK)
    {
        return st;
    }

    (void)jhm1400_spi_write_cmd(JHM1400_CMD_SET_REG_AFE_CFG2, JHM1400_AFE_CFG2);
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_ready(timeout_ms);
    if (st != JHM1400_OK)
    {
        return st;
    }
#endif
#endif

#if JHM1400_WORK_MODE == JHM1400_MODE_CYC
    /* 寄存器配置完成后再切 CYC；进入后立即把测量命令设为最后一条，使其自动周期执行 */
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_START_CYC, 0U);
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_mode(JHM1400_MODE_CYC, timeout_ms);
    if (st != JHM1400_OK)
    {
        return st;
    }

#if DPS_JHM1400_USE_CAL
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_BT_MEAS, (uint16_t)((uint16_t)osr << 8));
#else
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_B_MEAS, 0U);
#endif
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_ready(timeout_ms);
    if (st != JHM1400_OK)
    {
        return st;
    }
#endif

    /* 5. 丢弃首帧，避免 AFE 刚上电/刚换配置的偏差进入测量 */
    for (i = 0U; i < (uint8_t)JHM1400_PREHEAT_SAMPLES; i++)
    {
        st = jhm1400_read_raw(&discard, timeout_ms);
        if (st != JHM1400_OK)
        {
            return st;
        }
    }

    return JHM1400_OK;
}

/**
* @brief  触发一次测量并读取电桥值
* @param  raw        输出：原始电桥值
* @param  timeout_ms 等待转换完成的超时，ms
* @retval JHM1400_OK / JHM1400_ERR_PARAM / JHM1400_ERR_TIMEOUT / JHM1400_ERR_COMM
* @note   NOR/CMD：原始模式发 0xAD 读 4 字节，校准模式发 0xAC 读 6 字节；
*         CYC：芯片自动周期测量，这里等待一次新转换完成后直接读输出缓冲区。
*         原始模式 24 位补码符号扩展（SDK 的解析没有符号扩展，这里修正）；
*         校准模式 20 位无符号电桥左移 4 位，温度字段丢弃。
*/
jhm1400_status_t jhm1400_read_raw(int32_t *raw, uint32_t timeout_ms)
{
    uint8_t frame[JHM1400_CAL_FRAME_LEN];
    jhm1400_status_t st;
    uint32_t value;
#if DPS_JHM1400_USE_CAL
    uint8_t osr;
#endif

    if (raw == RT_NULL)
    {
        return JHM1400_ERR_PARAM;
    }

#if DPS_JHM1400_USE_CAL
    osr = (uint8_t)(((JHM1400_OSR_T & 0x07U) << 4) | (JHM1400_OSR_P & 0x07U));
#endif

#if JHM1400_WORK_MODE == JHM1400_MODE_CYC
    /* CYC：芯片自动周期转换，等待一次新转换完成，直接读取最新结果 */
    st = jhm1400_wait_new_conversion(timeout_ms);
    if (st != JHM1400_OK)
    {
        return st;
    }
#else
#if DPS_JHM1400_USE_CAL
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_BT_MEAS, (uint16_t)((uint16_t)osr << 8));
#else
    (void)jhm1400_spi_write_cmd(JHM1400_CMD_B_MEAS, 0U);
#endif
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_ready(timeout_ms);
    if (st != JHM1400_OK)
    {
        return st;
    }
#endif

#if DPS_JHM1400_USE_CAL
    st = jhm1400_spi_read_frame(frame, JHM1400_CAL_FRAME_LEN);
    if (st != JHM1400_OK)
    {
        return st;
    }

    /* Bridge[19:0] 在 frame[1]~frame[3] 的高 4 位；温度 frame[3] 低 4 位~frame[5] 丢弃 */
    value = ((uint32_t)frame[1] << 12) |
            ((uint32_t)frame[2] << 4) |
            ((uint32_t)frame[3] >> 4);
    *raw = (int32_t)(value << 4);
#else
    st = jhm1400_spi_read_frame(frame, JHM1400_B_RAW_FRAME_LEN);
    if (st != JHM1400_OK)
    {
        return st;
    }

    value = ((uint32_t)frame[1] << 16) |
            ((uint32_t)frame[2] << 8) |
            (uint32_t)frame[3];

    /* 24 位补码符号扩展到 32 位 */
    if ((value & 0x00800000UL) != 0U)
    {
        value |= 0xFF000000UL;
    }

    *raw = (int32_t)value;
#endif

    return JHM1400_OK;
}

/**
* @brief  设置输入放大倍数（文档 PGA，1~128）
* @param  pga        目标总增益
* @param  timeout_ms 等待 ready 的超时（ms）
* @retval JHM1400_OK / JHM1400_ERR_TIMEOUT / JHM1400_ERR_COMM
* @note   枚举 4×4×8=128 种 GAIN1/2/3 组合，取总增益最接近 pga 的一组写入 AFE_CFG1；
*         保留 AFE_CFG1 的其它位（EXT_TEMP_EN/AMP_POLAR/VOFFSET_POLAR/VOFFSET）。
*/
jhm1400_status_t jhm1400_set_gain(uint8_t pga, uint32_t timeout_ms)
{
#if JHM1400_AFE_CFG_WRITE && !DPS_JHM1400_USE_CAL
    static const int32_t g1_x10[4] = { 20, 50, 133, 400 };
    static const int32_t g2_x10[4] = { 20, 30, 50, 70 };
    static const int32_t g3_x10[8] = { 11, 12, 13, 14, 15, 16, 17, 18 };
    int32_t target;
    int32_t best_diff = 0x7FFFFFFF;
    uint8_t best1 = 0U;
    uint8_t best2 = 0U;
    uint8_t best3 = 0U;
    uint8_t i;
    uint8_t j;
    uint8_t k;
    uint16_t cfg;
    jhm1400_status_t st;

    if (pga < 1U)
    {
        pga = 1U;
    }
    if (pga > 128U)
    {
        pga = 128U;
    }
    if (timeout_ms == 0U)
    {
        timeout_ms = JHM1400_INIT_TIMEOUT_MS;
    }

    target = (int32_t)pga * 1000;

    for (i = 0U; i < 4U; i++)
    {
        for (j = 0U; j < 4U; j++)
        {
            for (k = 0U; k < 8U; k++)
            {
                int32_t prod = g1_x10[i] * g2_x10[j] * g3_x10[k];
                int32_t diff = prod - target;

                if (diff < 0)
                {
                    diff = -diff;
                }
                if (diff < best_diff)
                {
                    best_diff = diff;
                    best1 = i;
                    best2 = j;
                    best3 = k;
                }
            }
        }
    }

    cfg = (uint16_t)((JHM1400_AFE_CFG1 & ~0x7FU) |
                     ((uint16_t)best3 << 4) | ((uint16_t)best2 << 2) | (uint16_t)best1);

    (void)jhm1400_spi_write_cmd(JHM1400_CMD_SET_REG_AFE_CFG1, cfg);
    rt_thread_mdelay(JHM1400_CMD_SETTLE_MS);
    st = jhm1400_wait_ready(timeout_ms);

    return st;
#else
    (void)pga;
    (void)timeout_ms;
    return JHM1400_OK;
#endif
}

#endif /* DPS_SENSOR_JHM1400F */
