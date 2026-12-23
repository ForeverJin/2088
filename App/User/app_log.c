/************************************************************************************************/
/**
* @file               app_log.c
* @author             2088 Project
* @brief              日志服务实现：按 APP_LOG_PERIOD_MS（500 ms，2 Hz）打印一行运行状态，支持编译期/运行期开关。
*
**************************************************************************************************
* @attention
* 线程模型（无堆、静态线程）：
*   日志不再单独建线程，由菜单线程每轮（10 ms）调用 app_log_service()：
*   每次轮询 RTT 下行命令，按 rt_tick_get() 每 APP_LOG_PERIOD_MS 打一行状态。
*   这样省下一个 448 B 栈 + 120 B TCB；日志链最深 324 B，小于菜单线程现有 604 B 调用链，
*   菜单栈不需要增大。关闭日志时仍保留命令轮询，可通过 RTT 下行命令重新打开。
*
* 运行期开关走 RTT 通道 0 的下行缓冲：按行（\r 或 \n 结束）累积最多 15 个字符后
* 比较命令，未知命令回一行提示。没有上位机写入时 HasKey() 恒为 0，轮询开销可以忽略。
*
* DPS_USING_LOG/DPS_USING_RTT 任一为 0 时，本文件的静态缓冲、命令解析和状态行
* 全部被条件编译剔除，app_log_service() 为空函数。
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
#include "sensor.h"

#if DPS_USING_LOG && DPS_USING_RTT
#include "dps_rtt.h"
#endif

/*-------------------------------------------defines--------------------------------------------*/
#define APP_LOG_CMD_MAX                 (16U)       /* 命令缓冲，含结束符 */
#define APP_LOG_UPTIME_MAX              (999999UL)  /* 秒；限制在 6 位，保证整行不超过控制台缓冲 */

/*-------------------------------------------variables------------------------------------------*/
#if DPS_USING_LOG && DPS_USING_RTT
static volatile bool    s_log_enabled = true;
static char             s_cmd_buffer[APP_LOG_CMD_MAX];
static uint8_t          s_cmd_length = 0U;
static rt_tick_t        s_last_report_tick;      /* 上一次状态行节拍 */
#endif

/*-------------------------------------------functions------------------------------------------*/
#if DPS_USING_LOG && DPS_USING_RTT
/**
* @brief  把当前 GX1832 温度格式化为一行内的短文本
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
    int32_t pressure_centi;
    int32_t pressure_abs;
    unsigned long uptime;
    char temp_text[8];

    app_measure_snapshot(&meas);
    app_log_format_temp(temp_text, sizeof(temp_text));

    /* 内部压力是 kPa，日志沿用文档口径 0.01 MPa；允许负值 */
    pressure_centi = (meas.pressure >= 0) ? ((meas.pressure + 5) / 10)
                                          : ((meas.pressure - 5) / 10);
    pressure_abs = (pressure_centi < 0) ? -pressure_centi : pressure_centi;

    uptime = (unsigned long)(rt_tick_get() / RT_TICK_PER_SECOND);
    if (uptime > APP_LOG_UPTIME_MAX)
    {
        uptime = APP_LOG_UPTIME_MAX;
    }

    if (meas.valid)
    {
        rt_kprintf("L %lus P=%s%d.%02d r=%d c=1 s=%u T=%s\r\n",
                   uptime,
                   (pressure_centi < 0) ? "-" : "",
                   (int)(pressure_abs / 100),
                   (int)(pressure_abs % 100),
                   (int)meas.raw,
                   meas.saturated ? 1U : 0U,
                   temp_text);
    }
    else
    {
        rt_kprintf("L %lus P=---- r=%d c=0 s=%u T=%s\r\n",
                   uptime,
                   (int)meas.raw,
                   meas.saturated ? 1U : 0U,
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
#endif /* DPS_USING_LOG && DPS_USING_RTT */

/**
* @brief  日志服务：轮询下行命令，并按周期打印状态行
* @retval 无
* @note   由菜单线程每轮（10 ms）调用，不建线程、不阻塞。
*         首次调用后每隔 APP_LOG_PERIOD_MS 打一行；关闭日志时只轮询命令。
*         DPS_USING_LOG/DPS_USING_RTT 任一为 0 时整体编译为空。
*/
void app_log_service(void)
{
#if DPS_USING_LOG && DPS_USING_RTT
    rt_tick_t now = rt_tick_get();

    app_log_poll_command();

    if ((rt_tick_t)(now - s_last_report_tick) >= APP_LOG_PERIOD_MS)
    {
        s_last_report_tick = now;

        if (s_log_enabled)
        {
            app_log_report();
        }
    }
#endif
}

/**
* @brief  初始化日志服务
* @retval RT_EOK 成功（编译期关闭或 RTT 关闭时也返回 RT_EOK）
* @note   不再创建线程，只复位运行期状态；真正的周期打印在 app_log_service()。
*/
rt_err_t app_log_init(void)
{
#if DPS_USING_LOG && DPS_USING_RTT
    s_log_enabled = true;
    s_cmd_length = 0U;
    s_last_report_tick = rt_tick_get();

    rt_kprintf("log: service started, period %d ms\r\n", APP_LOG_PERIOD_MS);
#endif

    return RT_EOK;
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
