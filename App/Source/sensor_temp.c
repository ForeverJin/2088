/************************************************************************************************/
/**
* @file               sensor_temp.c
* @author             2088 Project
* @brief              PT100 温度采集实现：ADC 轮询、去极值均值、比值法求电阻、查表插值。
*
*                     分压电路默认（见 dps_board.h）：
*                       VREF ── R_ref(1k) ──┬── PA3 / ADC_IN3
*                                            └── PT100 ── GND
*                     ADC 码与电阻的关系：
*                       code = 4095 × R_pt / (R_ref + R_pt)
*                       R_pt = R_ref × code / (4095 − code)
*                     比值法消去了 VREF，VDDA 的绝对精度不影响结果；但分压上端必须与
*                     ADC 参考同源。PT100 接 VREF 的相反接法由 DPS_TEMP_PT100_TO_GND=0 选择。
*
*                     PT100 阻值表采用 IEC 60751（α=0.00385）Callendar-Van Dusen 公式：
*                       t ≥ 0：R = R0(1 + A t + B t²)
*                       t < 0：R = R0(1 + A t + B t² + C(t − 100)t³)
*                     表内按 1 °C 步进存放 0.01 Ω 整数，区间线性插值。1 °C 步进时
*                     插值误差远小于 0.01 °C，可忽略。
*
*                     ADC 采样 8 点，排序后丢弃 2 大 2 小，取中间 4 点均值；温度再过
*                     一阶 IIR（旧值 3/4 + 新值 1/4），抑制 12 位 ADC 的量化跳动。
*                     采样失败或换算越界时立即把温度置为无效，并重置滤波状态。
*
**************************************************************************************************
* @attention
* 1. ADC 转换等待有循环上限（SENSOR_TEMP_ADC_GUARD），ADC 异常时不会永久阻塞；
*    但仍不要在其他线程并发调用 sensor_temp_update()（单读者约定同 CS1237）。
* 2. 校准函数 std_adc_calibrate() 内部是忙等，只能在初始化阶段调用。
* 3. 本文件不调用 std_delayus()/std_delayms()；微秒级等待统一用 rt_hw_us_delay()。
* 4. PT100 是 RTD 而非 NTC；若实物为 NTC，必须替换阻值表与分压参数。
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
#include "std.h"
#include "dps_board.h"
#include "sensor.h"
#include "sensor_temp.h"

/*-------------------------------------------defines--------------------------------------------*/
#if (DPS_TEMP_RREF_OHM < 1U) || (DPS_TEMP_RREF_OHM > 10000U)
#error "DPS_TEMP_RREF_OHM must be 1..10000 ohm (32-bit ratiometric math)"
#endif

#if (DPS_TEMP_PT100_TO_GND != 0) && (DPS_TEMP_PT100_TO_GND != 1)
#error "DPS_TEMP_PT100_TO_GND must be 0 or 1"
#endif

#define SENSOR_TEMP_TABLE_COUNT         ((uint16_t)(SENSOR_TEMP_TABLE_MAX_C - SENSOR_TEMP_TABLE_MIN_C + 1))
#define SENSOR_TEMP_SAMPLE_DISCARD      ((uint8_t)(SENSOR_TEMP_SAMPLE_NUM / 4U))    /* 两端各丢弃 2 点 */
#define SENSOR_TEMP_SAMPLE_KEEP         ((uint8_t)(SENSOR_TEMP_SAMPLE_NUM / 2U))    /* 中间 4 点 */
#define SENSOR_TEMP_RREF_CENTIOHM       ((uint32_t)DPS_TEMP_RREF_OHM * 100UL)
#define SENSOR_TEMP_EDGE_TOL_CENTIOHM   (50U)       /* 表端点容差：覆盖 12 位量化造成的 ±0.15 Ω 误差 */

/*-------------------------------------------variables------------------------------------------*/
/**
* @brief  PT100 阻值表，单位 0.01 Ω，索引 i 对应温度 (SENSOR_TEMP_TABLE_MIN_C + i) °C
* @note   由 IEC 60751 公式生成；抽查：−50 °C=8031、0 °C=10000、100 °C=13851、200 °C=17586。
*/
static const uint16_t s_pt100_centiohm[SENSOR_TEMP_TABLE_COUNT] =
{
    /*  -50.. -41 */  8031,  8070,  8110,  8150,  8189,  8229,  8269,  8308,  8348,  8387,
    /*  -40.. -31 */  8427,  8467,  8506,  8546,  8585,  8625,  8664,  8704,  8743,  8783,
    /*  -30.. -21 */  8822,  8862,  8901,  8940,  8980,  9019,  9059,  9098,  9137,  9177,
    /*  -20.. -11 */  9216,  9255,  9295,  9334,  9373,  9412,  9452,  9491,  9530,  9569,
    /*  -10..  -1 */  9609,  9648,  9687,  9726,  9765,  9804,  9844,  9883,  9922,  9961,
    /*    0..   9 */ 10000, 10039, 10078, 10117, 10156, 10195, 10234, 10273, 10312, 10351,
    /*   10..  19 */ 10390, 10429, 10468, 10507, 10546, 10585, 10624, 10663, 10702, 10740,
    /*   20..  29 */ 10779, 10818, 10857, 10896, 10935, 10973, 11012, 11051, 11090, 11129,
    /*   30..  39 */ 11167, 11206, 11245, 11283, 11322, 11361, 11400, 11438, 11477, 11515,
    /*   40..  49 */ 11554, 11593, 11631, 11670, 11708, 11747, 11786, 11824, 11863, 11901,
    /*   50..  59 */ 11940, 11978, 12017, 12055, 12094, 12132, 12171, 12209, 12247, 12286,
    /*   60..  69 */ 12324, 12363, 12401, 12439, 12478, 12516, 12554, 12593, 12631, 12669,
    /*   70..  79 */ 12708, 12746, 12784, 12822, 12861, 12899, 12937, 12975, 13013, 13052,
    /*   80..  89 */ 13090, 13128, 13166, 13204, 13242, 13280, 13318, 13357, 13395, 13433,
    /*   90..  99 */ 13471, 13509, 13547, 13585, 13623, 13661, 13699, 13737, 13775, 13813,
    /*  100.. 109 */ 13851, 13888, 13926, 13964, 14002, 14040, 14078, 14116, 14154, 14191,
    /*  110.. 119 */ 14229, 14267, 14305, 14343, 14380, 14418, 14456, 14494, 14531, 14569,
    /*  120.. 129 */ 14607, 14644, 14682, 14720, 14757, 14795, 14833, 14870, 14908, 14946,
    /*  130.. 139 */ 14983, 15021, 15058, 15096, 15133, 15171, 15208, 15246, 15283, 15321,
    /*  140.. 149 */ 15358, 15396, 15433, 15471, 15508, 15546, 15583, 15620, 15658, 15695,
    /*  150.. 159 */ 15733, 15770, 15807, 15845, 15882, 15919, 15956, 15994, 16031, 16068,
    /*  160.. 169 */ 16105, 16143, 16180, 16217, 16254, 16291, 16329, 16366, 16403, 16440,
    /*  170.. 179 */ 16477, 16514, 16551, 16589, 16626, 16663, 16700, 16737, 16774, 16811,
    /*  180.. 189 */ 16848, 16885, 16922, 16959, 16996, 17033, 17070, 17107, 17143, 17180,
    /*  190.. 199 */ 17217, 17254, 17291, 17328, 17365, 17402, 17438, 17475, 17512, 17549,
    /*       200 */ 17586,
};

static bool    s_filter_ready = false;      /* 温度 IIR 是否已用首个有效值初始化 */
static bool    s_has_read = false;          /* 是否已经执行过一次采样（限速用） */
static bool    s_last_valid = false;        /* 上一次更新结果 */
static int32_t s_filtered_01c = 0;          /* 温度 IIR 状态，0.1 °C */
static rt_tick_t s_last_tick = 0;           /* 上一次采样时刻 */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  带符号四舍五入的整数除法
* @param  numerator   分子
* @param  denominator 分母（正数）
* @retval int32_t 商
*/
static int32_t sensor_temp_round_div(int32_t numerator, int32_t denominator)
{
    if (numerator >= 0)
    {
        return (numerator + (denominator / 2)) / denominator;
    }

    return (numerator - (denominator / 2)) / denominator;
}

/**
* @brief  ADC 自校准（按厂商 ADC_Poll 示例的顺序）
* @retval 无
* @note   校准前 ADC 必须已使能且时钟 ≤16 MHz；校准使用单次转换、3 周期采样，
*         并关闭 EOC/EOS/EOSAMP 中断。结束后关闭 ADC，由正常采样配置重新使能。
*/
static void sensor_temp_adc_calibrate(void)
{
    std_adc_init_t cfg = { 0 };

    std_adc_disable();

    cfg.clock_presc = ADC_CLK_DIV3;                 /* 48 MHz / 3 = 16 MHz，手册上限 */
    cfg.conver_mode = ADC_SINGLE_CONVER_MODE;
    cfg.overrun_mode = ADC_OVRN_MODE_OVERWRITTEN;
    cfg.trigger_edge = ADC_TRIG_SW;
    cfg.sampt = ADC_SAMPTIME_3CYCLES;
    cfg.scan_dir = ADC_SCAN_DIR_FORWARD;
    std_adc_init(&cfg);
    std_adc_fix_sequence_channel_disable(ADC_CHANNEL_ALL);

    std_adc_mode_config(ADC_MODE_INTERVAL);
    std_adc_enable();
    rt_hw_us_delay(ADC_EN_DELAY);

    std_adc_interrupt_disable(ADC_INTERRUPT_EOC | ADC_INTERRUPT_EOS | ADC_INTERRUPT_EOSAMP);
    std_adc_calibrate(SENSOR_TEMP_CAL_NUM);

    std_adc_disable();
}

/**
* @brief  启动一次转换并读取 ADC 码
* @param  code 输出：12 位 ADC 码
* @retval true=成功，false=等待 EOC 超时
*/
static bool sensor_temp_adc_read(uint16_t *code)
{
    uint32_t guard = SENSOR_TEMP_ADC_GUARD;

    std_adc_start_conversion();

    while (!std_adc_get_flag(ADC_FLAG_EOC))
    {
        if (--guard == 0U)
        {
            /* 异常时停止本次转换并清状态，避免下一次 START 被忽略 */
            std_adc_stop_conversion();
            std_adc_clear_flag(ADC_FLAG_ALL);
            return false;
        }
    }

    std_adc_clear_flag(ADC_FLAG_EOC);
    *code = std_adc_get_conversion_value();

    return true;
}

/**
* @brief  采 8 点，排序后丢弃两端各 2 点，取中间 4 点均值
* @param  code 输出：平均后的 ADC 码
* @retval true=成功，false=任一次转换超时
*/
static bool sensor_temp_read_code(uint16_t *code)
{
    uint16_t samples[SENSOR_TEMP_SAMPLE_NUM];
    uint32_t sum = 0U;
    uint16_t key;
    uint8_t i;
    uint8_t j;

    for (i = 0U; i < (uint8_t)SENSOR_TEMP_SAMPLE_NUM; i++)
    {
        if (!sensor_temp_adc_read(&samples[i]))
        {
            return false;
        }
    }

    /* 插入排序，8 点数据量下比通用排序更小 */
    for (i = 1U; i < (uint8_t)SENSOR_TEMP_SAMPLE_NUM; i++)
    {
        key = samples[i];
        j = i;

        while ((j > 0U) && (samples[j - 1U] > key))
        {
            samples[j] = samples[j - 1U];
            j--;
        }

        samples[j] = key;
    }

    for (i = SENSOR_TEMP_SAMPLE_DISCARD; i < (uint8_t)(SENSOR_TEMP_SAMPLE_NUM - SENSOR_TEMP_SAMPLE_DISCARD); i++)
    {
        sum += samples[i];
    }

    *code = (uint16_t)((sum + (SENSOR_TEMP_SAMPLE_KEEP / 2U)) / SENSOR_TEMP_SAMPLE_KEEP);

    return true;
}

/**
* @brief  ADC 码换算 PT100 电阻
* @param  code        ADC 码
* @param  r_centiohm  输出：电阻，0.01 Ω
* @retval true=成功，false=码值落在开路/短路端点
*/
static bool sensor_temp_code_to_centiohm(uint16_t code, uint32_t *r_centiohm)
{
    if ((code == 0U) || (code >= ADC_CONVER_SCALE))
    {
        return false;
    }

#if DPS_TEMP_PT100_TO_GND
    *r_centiohm = (SENSOR_TEMP_RREF_CENTIOHM * (uint32_t)code) / (uint32_t)(ADC_CONVER_SCALE - code);
#else
    *r_centiohm = (SENSOR_TEMP_RREF_CENTIOHM * (uint32_t)(ADC_CONVER_SCALE - code)) / (uint32_t)code;
#endif

    return true;
}

/**
* @brief  电阻查表并线性插值得到温度
* @param  r_centiohm 电阻，0.01 Ω
* @param  t_01c      输出：温度，0.1 °C
* @retval true=在表范围内，false=超出 −50~200 °C
*/
static bool sensor_temp_centiohm_to_01c(uint32_t r_centiohm, int32_t *t_01c)
{
    uint16_t lo = 0U;
    uint16_t hi = (uint16_t)(SENSOR_TEMP_TABLE_COUNT - 1U);
    uint16_t mid;
    uint32_t fraction;

    if (r_centiohm < s_pt100_centiohm[lo])
    {
        /* 端点附近由 ADC 量化引起的微小越界按端点处理，避免 -50/200 °C 被误判无效 */
        if ((s_pt100_centiohm[lo] - r_centiohm) <= SENSOR_TEMP_EDGE_TOL_CENTIOHM)
        {
            *t_01c = (int32_t)SENSOR_TEMP_TABLE_MIN_C * 10;
            return true;
        }

        return false;
    }

    if (r_centiohm > s_pt100_centiohm[hi])
    {
        if ((r_centiohm - s_pt100_centiohm[hi]) <= SENSOR_TEMP_EDGE_TOL_CENTIOHM)
        {
            *t_01c = (int32_t)SENSOR_TEMP_TABLE_MAX_C * 10;
            return true;
        }

        return false;
    }

    if (r_centiohm == s_pt100_centiohm[hi])
    {
        *t_01c = (int32_t)SENSOR_TEMP_TABLE_MAX_C * 10;
        return true;
    }

    /* 找到 s_pt100_centiohm[lo] <= r < s_pt100_centiohm[lo+1] */
    while ((uint16_t)(hi - lo) > 1U)
    {
        mid = (uint16_t)((lo + hi) / 2U);

        if (s_pt100_centiohm[mid] <= r_centiohm)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }

    fraction = ((r_centiohm - s_pt100_centiohm[lo]) * 10U) /
               (uint32_t)(s_pt100_centiohm[lo + 1U] - s_pt100_centiohm[lo]);

    *t_01c = (((int32_t)SENSOR_TEMP_TABLE_MIN_C + (int32_t)lo) * 10) + (int32_t)fraction;

    return true;
}

/**
* @brief  完成一次完整采样：ADC → 电阻 → 温度 → IIR
* @param  t_01c 输出：温度，0.1 °C
* @retval true=成功
*/
static bool sensor_temp_sample(int32_t *t_01c)
{
    uint16_t code;
    uint32_t r_centiohm;
    int32_t temperature;

    if (!sensor_temp_read_code(&code))
    {
        return false;
    }

    if (!sensor_temp_code_to_centiohm(code, &r_centiohm))
    {
        return false;
    }

    if (!sensor_temp_centiohm_to_01c(r_centiohm, &temperature))
    {
        return false;
    }

    if (!s_filter_ready)
    {
        s_filtered_01c = temperature;
        s_filter_ready = true;
    }
    else
    {
        s_filtered_01c = sensor_temp_round_div((s_filtered_01c * 3) + temperature, 4);
    }

    *t_01c = s_filtered_01c;

    return true;
}

/**
* @brief  初始化 PT100 温度采集
* @retval 无
* @note   引脚先切模拟输入，再使能 ADC 时钟；校准与正常采样分两套配置，
*         与厂商 ADC_Poll 示例一致。
*/
void sensor_temp_init(void)
{
    std_adc_init_t cfg = { 0 };
    std_gpio_init_t gpio = { 0 };

    /* PA3：模拟输入，无上下拉，避免影响分压 */
    std_rcc_gpio_clk_enable(DPS_TEMP_ADC_GPIO_CLK);
    gpio.pin = DPS_TEMP_ADC_PIN;
    gpio.mode = GPIO_MODE_ANALOG;
    gpio.pull = GPIO_NOPULL;
    std_gpio_init(DPS_TEMP_ADC_PORT, &gpio);

    /* ADC 时钟 + 自校准 */
    std_rcc_apb2_clk_enable(RCC_PERIPH_CLK_ADC);
    sensor_temp_adc_calibrate();

    /* 正常采样配置：16 MHz、软件触发、单次转换、119 周期采样（源阻抗约 100 Ω） */
    cfg.clock_presc = ADC_CLK_DIV3;
    cfg.conver_mode = ADC_SINGLE_CONVER_MODE;
    cfg.overrun_mode = ADC_OVRN_MODE_OVERWRITTEN;
    cfg.trigger_edge = ADC_TRIG_SW;
    cfg.sampt = ADC_SAMPTIME_119CYCLES;
    cfg.scan_dir = ADC_SCAN_DIR_FORWARD;
    std_adc_init(&cfg);

    std_adc_fix_sequence_channel_disable(ADC_CHANNEL_ALL);
    std_adc_fix_sequence_channel_enable(DPS_TEMP_ADC_CHANNEL);

    /* 等待模式：未及时读取 DR 时 ADC 暂停，避免静默覆盖 */
    std_adc_wait_mode_enable();
    std_adc_mode_config(ADC_MODE_INTERVAL);

    std_adc_enable();
    rt_hw_us_delay(ADC_EN_DELAY);
    std_adc_clear_flag(ADC_FLAG_ALL);

    s_filter_ready = false;
    s_has_read = false;
    s_last_valid = false;
    s_filtered_01c = 0;
    s_last_tick = 0U;

    sensor_set_temperature(0, false);
}

/**
* @brief  采样一次 PT100 并更新传感器温度接口（按 SENSOR_TEMP_PERIOD_MS 限速）
* @retval true=温度有效
* @note   仅测量线程调用。未到周期时直接返回上次结果，不访问 ADC。
*/
bool sensor_temp_update(void)
{
    int32_t temperature = 0;
    rt_tick_t now;
    bool valid;

    now = rt_tick_get();

    if (s_has_read &&
        ((rt_tick_t)(now - s_last_tick) < rt_tick_from_millisecond((rt_int32_t)SENSOR_TEMP_PERIOD_MS)))
    {
        return s_last_valid;
    }

    s_last_tick = now;
    s_has_read = true;

    valid = sensor_temp_sample(&temperature);

    if (valid)
    {
        sensor_set_temperature(temperature, true);
    }
    else
    {
        /* 开路/短路/超范围：立即失效，并让下一次有效采样重新建立滤波 */
        s_filter_ready = false;
        s_filtered_01c = 0;
        sensor_set_temperature(0, false);
    }

    s_last_valid = valid;

    return valid;
}
