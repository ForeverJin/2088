/************************************************************************************************/
/**
* @file               app_log.c
* @author             2088 Project
* @brief              日志线程实现：每秒打印一行运行状态，支持编译期/运行期开关。
*
**************************************************************************************************
* @attention
* 线程模型（无堆、静态线程）：
*   优先级 25，栈 512 B，周期 APP_LOG_PERIOD_MS。关闭日志时线程不退出，只跳过打印，
*   这样仍能通过 RTT 下行命令重新打开（退出线程后就再也收不到命令）。
*
* 运行期开关走 RTT 通道 0 的下行缓冲：每秒轮询 SEGGER_RTT_HasKey()/Read()，
* 按行（\r 或 \n 结束）累积最多 15 个字符后比较命令，未知命令回一行提示。
* 没有上位机写入时 HasKey() 恒为 0，轮询开销可以忽略。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
**************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include <string.h>
#include "app_log.h"
#include "app_measure.h"
#include "app_alarm.h"
#include "bsp_gpio.h"
#include "sensor.h"

#if DPS_USING_LOG && DPS_USING_RTT
#include "dps_rtt.h"
#endif

/*-------------------------------------------defines--------------------------------------------*/
#define APP_LOG_CMD_MAX                 (16U)       /* 命令缓冲，含结束符 */
#define APP_LOG_UPTIME_MAX              (999999UL)  /* 秒；限制在 6 位，保证整行不超过控制台缓冲 */

/*-------------------------------------------variables------------------------------------------*/
#if DPS_USING_LOG && DPS_USING_RTT
static struct rt_thread s_log_thread;
static rt_uint8_t       s_log_stack[APP_LOG_THREAD_STACK_SIZE];
static volatile bool    s_log_enabled = true;
static char             s_cmd_buffer[APP_LOG_CMD_MAX];
static uint8_t          s_cmd_length = 0U;
#endif

/*-------------------------------------------functions------------------------------------------*/
#if DPS_USING_LOG && DPS_USING_RTT
/**
* @brief  把当前 PT100 温度格式化为一行内的短文本
* @param  buf  输出缓冲
* @param  size 缓冲大小
* @retval 无
* @note   有效时输出 "25.3"/"-5.0"（0.1 °C），无效时输出 "--"。
*         温度可能为负，整数除法不能直接用 %d.%d 打印，先取绝对值再补符号。
*/
static void app_log_format_temp(char *buf, rt_size_t size)
{
    int32_t t_01c;
    int32_t t_abs;

    if (!sensor_get_temperature(&t_01c))
    {
        rt_snprintf(buf, size, "--");
        return;
    }

    t_abs = (t_01c < 0) ? -t_01c : t_01c;
    rt_snprintf(buf, size, "%s%d.%d",
                (t_01c < 0) ? "-" : "",
                (int)(t_abs / 10),
                (int)(t_abs % 10));
}

/**
* @brief  打印一行运行状态
* @retval 无
* @note   行长上限约 70 字符，低于 RT_CONSOLEBUF_SIZE-1（95），不会被截断。
*/
static void app_log_report(void)
{
    app_measure_t meas;
    int32_t weight;
    unsigned long uptime;
    char temp_text[8];

    app_measure_snapshot(&meas);
    app_log_format_temp(temp_text, sizeof(temp_text));

    /* W 始终按 P10～P13 换算重量，与 P9 无关；这样压力模式下也能看到称重结果 */
    weight = app_measure_pressure_to_weight(meas.pressure, param_get());

    uptime = (unsigned long)(rt_tick_get() / RT_TICK_PER_SECOND);
    if (uptime > APP_LOG_UPTIME_MAX)
    {
        uptime = APP_LOG_UPTIME_MAX;
    }

    if (meas.valid)
    {
        rt_kprintf("L %lus P=%d.%02d W=%d.%02d r=%d c=1 s=%u a=%u i=%u%u R=%u T=%s\r\n",
                   uptime,
                   (int)(meas.pressure / 100),
                   (int)(meas.pressure % 100),
                   (int)(weight / 100),
                   (int)(weight % 100),
                   (int)meas.raw,
                   meas.saturated ? 1U : 0U,
                   (unsigned int)app_alarm_display_code(),
                   bsp_input1_active() ? 1U : 0U,
                   bsp_input2_active() ? 1U : 0U,
                   bsp_relay_get() ? 1U : 0U,
                   temp_text);
    }
    else
    {
        rt_kprintf("L %lus P=---- W=---- r=%d c=0 s=%u a=%u i=%u%u R=%u T=%s\r\n",
                   uptime,
                   (int)meas.raw,
                   meas.saturated ? 1U : 0U,
                   (unsigned int)app_alarm_display_code(),
                   bsp_input1_active() ? 1U : 0U,
                   bsp_input2_active() ? 1U : 0U,
                   bsp_relay_get() ? 1U : 0U,
                   temp_text);
    }
}

/**
* @brief  执行一条下行命令
* @param  cmd 以 '\0' 结尾的命令文本
* @retval 无
*/
static void app_log_handle_command(const char *cmd)
{
    if (strcmp(cmd, "log on") == 0)
    {
        s_log_enabled = true;
        rt_kprintf("log: on\r\n");
    }
    else if (strcmp(cmd, "log off") == 0)
    {
        s_log_enabled = false;
        rt_kprintf("log: off\r\n");
    }
    else if ((strcmp(cmd, "log") == 0) || (strcmp(cmd, "help") == 0))
    {
        rt_kprintf("log: %s, commands: log on | log off\r\n", s_log_enabled ? "on" : "off");
    }
    else
    {
        rt_kprintf("log: unknown command '%s'\r\n", cmd);
    }
}

/**
* @brief  轮询 RTT 下行缓冲，按行解析命令
* @retval 无
* @note   无上位机输入时立即返回；读取失败（缓冲为空）时退出循环，不忙等。
*/
static void app_log_poll_command(void)
{
    char ch;

    while (SEGGER_RTT_HasKey())
    {
        if (SEGGER_RTT_Read(0U, &ch, 1U) != 1U)
        {
            break;
        }

        if ((ch == '\r') || (ch == '\n'))
        {
            if (s_cmd_length > 0U)
            {
                s_cmd_buffer[s_cmd_length] = '\0';
                app_log_handle_command(s_cmd_buffer);
                s_cmd_length = 0U;
            }
        }
        else if (s_cmd_length < (uint8_t)(APP_LOG_CMD_MAX - 1U))
        {
            s_cmd_buffer[s_cmd_length] = ch;
            s_cmd_length++;
        }
        else
        {
            /* 超长命令：丢弃整行，避免把后续字符拼成误判 */
            s_cmd_length = 0U;
        }
    }
}

/**
* @brief  日志线程入口
* @param  parameter 未使用
* @retval 无
*/
static void app_log_thread_entry(void *parameter)
{
    (void)parameter;

    for (;;)
    {
        app_log_poll_command();

        if (s_log_enabled)
        {
            app_log_report();
        }

        rt_thread_mdelay(APP_LOG_PERIOD_MS);
    }
}
#endif /* DPS_USING_LOG && DPS_USING_RTT */

/**
* @brief  初始化并启动日志线程
* @retval RT_EOK 成功或不适用；其他值为 rt_thread_init 失败码
*/
rt_err_t app_log_init(void)
{
#if DPS_USING_LOG && DPS_USING_RTT
    rt_err_t result;

    s_log_enabled = true;
    s_cmd_length = 0U;

    result = rt_thread_init(&s_log_thread, "log",
                            app_log_thread_entry, RT_NULL,
                            s_log_stack, sizeof(s_log_stack),
                            APP_LOG_THREAD_PRIORITY, APP_LOG_THREAD_TIMESLICE);
    if (result == RT_EOK)
    {
        rt_thread_startup(&s_log_thread);
        rt_kprintf("log: thread started, period %d ms\r\n", APP_LOG_PERIOD_MS);
    }

    return result;
#else
    return RT_EOK;
#endif
}

/**
* @brief  运行期开关日志输出
* @param  on true=输出，false=静默
* @retval 无
*/
void app_log_set_enabled(bool on)
{
#if DPS_USING_LOG && DPS_USING_RTT
    s_log_enabled = on;
    rt_kprintf("log: %s\r\n", on ? "on" : "off");
#else
    (void)on;
#endif
}

/**
* @brief  查询日志输出是否打开
* @retval true=在输出
*/
bool app_log_is_enabled(void)
{
#if DPS_USING_LOG && DPS_USING_RTT
    return s_log_enabled;
#else
    return false;
#endif
}
