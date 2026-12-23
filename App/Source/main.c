/************************************************************************************************/
/**
* @file               main.c
* @author             2088 Project
* @brief              应用主线程：启动横幅 + 复位原因 + 空闲钩子喂狗 + 测量线程。
*                     板级初始化在board.c的rt_hw_board_init()中完成
*                     （IWDG/时钟/SysTick），应用代码从这里开始。
*                     业务代码请在本文件里新增线程，或新建 app_xxx.c 并在
*                     MDK 工程与 eide.yml 两处同时登记。
*
**************************************************************************************************
* @attention
* Copyright (c) CEC Huada Electronic Design Co.,Ltd. All rights reserved.
*
*************************************************************************************************
*/

/*------------------------------------------includes--------------------------------------------*/
#include <rtthread.h>
#include "main.h"
#include "bsp_key.h"
#include "bsp_rs485.h"
#include "display.h"
#include "sensor.h"
#include "sensor_temp.h"
#include "app_cal.h"
#include "param.h"
#include "app_measure.h"
#include "app_log.h"
#include "app_modbus.h"
#include "app_menu.h"
/*-------------------------------------------defines--------------------------------------------*/
/* 测量线程参数（无堆静态线程模式：TCB+栈都是静态数组，不能用 rt_thread_create） */
#define APP_THREAD_STACK_SIZE    (448)                   /* 线程栈：callgraph 最深 364 B（含滤波 int64 除法），+64 B = 428，取 448 */
#define APP_THREAD_PRIORITY      (4)                     /* 低于菜单(3)，高于 modbus(5)/idle(7) */
#define APP_THREAD_TIMESLICE     (10)
#define APP_SAMPLE_PERIOD_MS     (APP_MEASURE_PERIOD_MS) /* 采样周期：100 ms（JHM1400F OSR=128 约 70 ms） */
/*-------------------------------------------variables-------------------------------------------*/
static struct rt_thread app_thread;                      /* 测量线程控制块 */
static rt_uint8_t app_stack[APP_THREAD_STACK_SIZE];      /* 测量线程静态栈 */

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  空闲线程钩子：喂独立看门狗
* @retval 无
* @note   调度器正常运转（有线程休眠让出CPU）时才会执行；
*         任何线程死循环/故障死等都会饿死idle→IWDG约4.1s后复位。
*/
static void idle_hook_feed_iwdg(void)
{
    std_iwdg_refresh();
}

/**
* @brief  测量线程入口：周期读压力 ADC，滤波/换算后更新测量快照
* @param  parameter 线程参数（未使用）
* @retval 无
* @note   传感器单读者：只有本线程访问压力 ADC 总线（JHM1400F 硬件 SPI1）；
*         按键标定（AdL~AdH/P96/P97）只读取本线程维护的“最近原始值”快照，不需要互斥量。
*         处理链：sensor_temp_update（每秒一次，GX1832）
*         → sensor_read → app_measure_update（COE/FIL/ZrO/dAL 与 Unt/dot 换算）。
*         周期性状态输出由日志服务（app_log.c，运行在菜单线程）负责。
*/
static void app_thread_entry(void *parameter)
{
    sensor_value_t sample = { 0, 0, false, false };
    app_measure_t meas;

    (void)parameter;

    while (1)
    {
        /* GX1832 温度：非阻塞状态机，先发起转换、约 800 ms 后由后续调用读回。
         * 温度更新到 sensor 层后，曲面模型（n>1）才有可用的温度输入。 */
        (void)sensor_temp_update();

        if (sensor_read(&sample, param_get(), SENSOR_READY_TIMEOUT_MS) == SENSOR_OK)
        {
            app_measure_update(&sample, param_get(), &meas);
        }
        else
        {
            app_measure_mark_invalid(&meas);
        }

        /* meas 只用于刷新 app_measure 模块内的快照（日志服务读取），本线程不再消费 */
        (void)meas;

        rt_thread_mdelay(APP_SAMPLE_PERIOD_MS);
    }
}

/**
* @brief  应用主线程入口
* @retval 无
*/
int main(void)
{
    rt_err_t err;
    uint16_t reset_flags;

    /* 注册空闲线程钩子喂狗（IWDG已在rt_hw_board_init中启动） */
    rt_thread_idle_sethook(idle_hook_feed_iwdg);

    rt_kprintf("\r\n===== CIU32F032x8 RT-Thread Nano template =====\r\n");

    /* 复位原因：IWDG标志=上次运行看门狗超时被强制复位（故障恢复的痕迹） */
    if (std_rcc_get_reset_flag(RCC_RESET_FLAG_IWDG))
    {
        rt_kprintf("!!! last reset by IWDG (watchdog timeout)\r\n");
    }
    /* 读后即清前先把全部复位标志快照下来（右规到bit0起：bit0=PVD bit1=LOCKUP
       bit3=NRST bit4=POR bit5=SW bit6=IWDG）。必须直接读RCC->CSR2：
       std_rcc_get_reset_flag返回bool（1/0），拿不到寄存器原值 */
    reset_flags = (uint16_t)((RCC->CSR2 & RCC_RESET_FLAG_ALL) >> RCC_CSR2_PVD_RSTF_POS);
    std_rcc_clear_reset_flags();
    rt_kprintf("reset flags: 0x%04X\r\n", (unsigned int)reset_flags);

    /* 按键初始化（引脚定义见 dps_board.h） */
    bsp_key_init();

    /* RS485 方向脚 + UART2 硬件初始化：默认接收态、9600-8N1。
     * 从站地址/波特率/校验在 param_init() 之后由 app_modbus_init() 按 Adr/bot/Pty 应用。 */
    bsp_rs485_init();

    /* 显示抽象层：后端由 rtconfig.h 的 DPS_DISPLAY_PANEL 条件编译选择。
     * 应用只调用 display_*；换屏只改 rtconfig.h 和后端文件，不改本文件。 */
    if (display_init(DISPLAY_DEFAULT_OPS) != RT_EOK)
    {
        rt_kprintf("!!! display init failed: %s\r\n", DISPLAY_DEFAULT_OPS->name);
    }
    else
    {
        rt_kprintf("display: %s ready\r\n", display_name());
    }
    /* PVD 电源监测：VDD 跌破阈值时中断里关 LCD 偏压/背光，避免掉电花屏。
     * 必须在 display_init() 之后（中断会调 display_power_off/on）。 */
    pvd_init();
#if DPS_DISPLAY_SELFTEST
    display_test_pattern();
#endif

    /* 传感器抽象层：后端固定为 JHM1400F（见 rtconfig.h），
     * 这里只做硬件初始化。标定数据由 param_init() 之后才可用，换算时再通过
     * param_get() 读取标定值。 */
    if (sensor_init(SENSOR_DEFAULT_OPS) != SENSOR_OK)
    {
        rt_kprintf("!!! sensor init failed: %s\r\n", SENSOR_DEFAULT_OPS->name);
    }
    else
    {
        rt_kprintf("sensor: %s ready\r\n", SENSOR_DEFAULT_OPS->name);
    }

    /* GX1832 单总线温度采集（PA3）：更新 sensor 层的温度输入，供曲面模型使用。
     * 必须在 sensor_init() 之后，sensor_init() 会清空温度状态。 */
    sensor_temp_init();
    rt_kprintf("temp: GX1832 on PA3 (1-Wire) ready\r\n");

    /* 参数加载：优先读 Flash 最后两页（A/B 双槽）；无合法记录时写入默认值。
     * 面板菜单在 End=SAVE 时调用 param_save() 保存全部参数。 */
    if (param_init() != PARAM_OK)
    {
        rt_kprintf("!!! param init failed, running with defaults\r\n");
    }

    /* RS485 / Modbus RTU 从站：按 Adr/bot/Pty 应用从站地址、波特率与校验，建 485 线程。
     * 必须在 param_init() 之后（要读参数）与 bsp_rs485_init() 之后（UART2 已就绪）。 */
    if (app_modbus_init() != RT_EOK)
    {
        rt_kprintf("!!! modbus init failed\r\n");
    }

#if DPS_USING_SENSOR_FIT && DPS_USING_CAL_SELFTEST
    /* 标定自检（仅调试构建启用），结果打印到 RTT：
     * - sensor_cal_selftest()：算法层，合成数据拟合/反解；
     * - app_cal_selftest()：接口层，按上位机前端的用法走一遍 app_cal_*()。 */
    sensor_cal_selftest();
    app_cal_selftest();
#endif

    /* 参数菜单线程：扫描三个按键并推进菜单状态机，必须在按键/参数之后启动。 */
    if (app_menu_init() != RT_EOK)
    {
        rt_kprintf("!!! menu thread init failed\r\n");
    }

    /* 日志服务：菜单线程每秒向 RTT 打印一行状态，支持运行期 "log on"/"log off"。
     * 本函数只复位状态；DPS_USING_LOG=0 或 DPS_USING_RTT=0 时模块编译为空。 */
    if (app_log_init() != RT_EOK)
    {
        rt_kprintf("!!! log init failed\r\n");
    }

    rt_kprintf("board: keys/sensor/param/rs485/menu/log initialized\r\n");

    /* 创建并启动测量线程（静态线程，无堆模式） */
    err = rt_thread_init(&app_thread, "measure",
                         app_thread_entry, RT_NULL,
                         app_stack, sizeof(app_stack),
                         APP_THREAD_PRIORITY, APP_THREAD_TIMESLICE);
    if (RT_EOK == err)
    {
        rt_thread_startup(&app_thread);
        rt_kprintf("measure thread started, period %d ms\r\n", APP_SAMPLE_PERIOD_MS);
    }
    else
    {
        rt_kprintf("!!! measure thread init failed: %d\r\n", (int)err);
    }

    /* 主线程保活：mdelay让出CPU（idle得以喂狗），主线程不得return */
    while (1)
    {
        rt_thread_mdelay(1000);
    }
}

/*-----------------------------------------------------------------------------------------------
 * 新增线程模板（复制到本文件上方，改名字/栈大小/优先级/入口函数即可；无堆模式必须静态创建）：
 *
 *   static struct rt_thread xxx_thread;
 *   static rt_uint8_t xxx_stack[384];
 *
 *   static void xxx_thread_entry(void *parameter)
 *   {
 *       (void)parameter;
 *       while (1)
 *       {
 *           // 业务处理
 *           rt_thread_mdelay(100);
 *       }
 *   }
 *
 *   // main() 里：
 *   rt_thread_init(&xxx_thread, "xxx", xxx_thread_entry, RT_NULL,
 *                  xxx_stack, sizeof(xxx_stack), 21, 10);
 *   rt_thread_startup(&xxx_thread);
 *
 * 注意事项：
 *   1. 所有等待用 rt_thread_mdelay/rt_sem_take 等阻塞接口，不要裸自旋等标志，
 *      否则 idle 饿死 → IWDG 约4.1s复位。
 *   2. 栈大小按实际最深调用链留余量（rt_kprintf 约 90~150B 栈深）。
 *   3. 线程间共享的 __IO 标志/16位量在 M0+ 上是单指令读写，可免锁；
 *      多字段结构体请用关中断或信号量保护。
 *---------------------------------------------------------------------------------------------*/
