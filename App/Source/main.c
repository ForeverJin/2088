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
#include "bsp_gpio.h"
#include "bsp_key.h"
#include "display.h"
#include "sensor.h"
#include "sensor_temp.h"
#include "app_cal.h"
#include "param.h"
#include "app_measure.h"
#include "app_alarm.h"
#include "app_log.h"
#include "app_menu.h"
/*-------------------------------------------defines--------------------------------------------*/
/* 测量线程参数（无堆静态线程模式：TCB+栈都是静态数组，不能用 rt_thread_create） */
#define APP_THREAD_STACK_SIZE    (512)                   /* 线程栈：含滤波int64除法与报警日志深度 */
#define APP_THREAD_PRIORITY      (20)                    /* 低于菜单(15)/主线程(10)，高于idle */
#define APP_THREAD_TIMESLICE     (10)
#define APP_SAMPLE_PERIOD_MS     (APP_MEASURE_PERIOD_MS) /* 采样周期：CS1237 默认 10Hz */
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
* @brief  测量线程入口：周期读 CS1237，滤波/换算后驱动报警
* @param  parameter 线程参数（未使用）
* @retval 无
* @note   传感器单读者：只有本线程访问 CS1237 总线；P99 标定只读取本线程维护的
*         “最近原始值”快照，因此不需要互斥量。
*         处理链：sensor_temp_update（每秒一次，PT100）
*         → sensor_read → app_measure_update（P17 滤波 / P9 换算）→ app_alarm_update
*         （E.1～E.5、继电器、指示灯）。
*         周期性状态输出由日志线程（app_log.c）负责，本线程只在报警跳变时打印，
*         避免同一个信息每秒被打印两遍。
*/
static void app_thread_entry(void *parameter)
{
    sensor_value_t sample = { 0, 0, false, false };
    app_measure_t meas;

    (void)parameter;

    while (1)
    {
        /* PT100 温度：内部按 SENSOR_TEMP_PERIOD_MS 限速，未到周期立即返回。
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

        app_alarm_update(&meas, param_get());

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

    /* 板级外设初始化（引脚定义见 dps_board.h，依据硬件连接说明）
     * 顺序：先让继电器/指示灯处于安全电平，再初始化按键，最后压力接口。
     * 初始化后继电器保持释放、指示灯全灭。 */
    bsp_gpio_init();
    bsp_key_init();

    /* 显示抽象层：后端由 rtconfig.h 的 DPS_DISPLAY_* 选择。
     * 应用只调用 display_*；换屏时新增/替换 backend，不改本文件。 */
    if (display_init(DISPLAY_DEFAULT_OPS) != RT_EOK)
    {
        rt_kprintf("!!! display init failed: %s\r\n", DISPLAY_DEFAULT_OPS->name);
    }
    else
    {
        rt_kprintf("display: %s ready\r\n", display_name());
    }
#if DPS_DISPLAY_SELFTEST
    display_test_pattern();
#endif

    /* 传感器抽象层：绑定 CS1237 后端并配置引脚。标定数据由 param_init() 之后才可用，
     * 因此这里只做硬件初始化，换算时再通过 param_get() 读取标定值。 */
    if (sensor_init(&sensor_cs1237_ops) != SENSOR_OK)
    {
        rt_kprintf("!!! sensor init failed\r\n");
    }

    /* PT100 温度采集（PA3/ADC_IN3）：更新 sensor 层的温度输入，供曲面模型使用。
     * 必须在 sensor_init() 之后，sensor_init() 会清空温度状态。 */
    sensor_temp_init();
    rt_kprintf("temp: PT100 on ADC_IN3 (PA3) ready\r\n");

    /* 参数加载：优先读 Flash 最后两页（A/B 双槽）；无合法记录时写入默认值。
     * 菜单中选中 P8 并确认时调用 param_save() 保存全部参数。 */
    if (param_init() != PARAM_OK)
    {
        rt_kprintf("!!! param init failed, running with defaults\r\n");
    }

#if DPS_USING_SENSOR_FIT && DPS_USING_CAL_SELFTEST
    /* 标定自检（仅调试构建启用），结果打印到 RTT：
     * - sensor_cal_selftest()：算法层，合成数据拟合/反解；
     * - app_cal_selftest()：接口层，按上位机前端的用法走一遍 app_cal_*()。 */
    sensor_cal_selftest();
    app_cal_selftest();
#endif

    /* 检测/报警层：无报警时按 P18（常闭/常开）建立继电器初始状态，指示灯复位。
     * 必须在 param_init() 之后（读取 P18）、测量线程启动之前调用。 */
    app_alarm_init();

    /* 参数菜单线程：扫描三个按键并推进菜单状态机，必须在按键/参数之后启动。 */
    if (app_menu_init() != RT_EOK)
    {
        rt_kprintf("!!! menu thread init failed\r\n");
    }

    /* 日志线程：每秒向 RTT 打印一行状态，支持运行期 "log on"/"log off"。
     * DPS_USING_LOG=0 或 DPS_USING_RTT=0 时直接返回，不创建线程。 */
    if (app_log_init() != RT_EOK)
    {
        rt_kprintf("!!! log thread init failed\r\n");
    }

    rt_kprintf("board: relay/keys/sensor/param/menu/alarm/log initialized\r\n");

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
