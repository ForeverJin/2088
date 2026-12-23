/************************************************************************************************/
/**
* @file               main.c
* @author             2088 Project
* @brief              应用入口：启动横幅与复位原因；初始化各模块并静态创建菜单、485、测量线程。
*                     板级初始化（IWDG/时钟/SysTick）在 board.c 的 rt_hw_board_init() 中完成。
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
/* 无堆静态线程：TCB/栈为静态数组，栈预算 = callgraph 最深链 + 64 B（中断帧 + PendSV 保存）。 */
#define APP_THREAD_TIMESLICE         (10)

#define MEASURE_THREAD_STACK_SIZE    (448)
#define MEASURE_THREAD_PRIORITY      (4)
#define APP_SAMPLE_PERIOD_MS         (APP_MEASURE_PERIOD_MS) /* 100 ms（JHM1400F OSR=128 约 70 ms） */

#if DPS_USING_SENSOR_FIT
#define MENU_THREAD_STACK_SIZE       (768)
#else
#define MENU_THREAD_STACK_SIZE       (512)
#endif
#define MENU_THREAD_PRIORITY         (3)
#define MENU_THREAD_PERIOD_MS        (10U)

#define MODBUS_THREAD_STACK_SIZE     (448U)
#define MODBUS_THREAD_PRIORITY       (5U)

/*-------------------------------------------variables-------------------------------------------*/
static struct rt_thread measure_thread;
static rt_uint8_t       measure_stack[MEASURE_THREAD_STACK_SIZE];

static struct rt_thread menu_thread;
static rt_uint8_t       menu_stack[MENU_THREAD_STACK_SIZE];

static struct rt_thread modbus_thread;
static rt_uint8_t       modbus_stack[MODBUS_THREAD_STACK_SIZE];

/*-------------------------------------------functions------------------------------------------*/
/**
* @brief  空闲线程钩子：喂看门狗
* @note   任何线程长期不让出 CPU 都会饿死 idle，约 4.1 s 后 IWDG 复位。
*/
static void idle_hook_feed_iwdg(void)
{
    std_iwdg_refresh();
}

/**
* @brief  测量线程：周期采样压力/温度并更新测量快照
* @note   传感器单读者：只有本线程访问 JHM1400F 的 SPI1；标定只读 sensor 层快照。
*/
static void measure_thread_entry(void *parameter)
{
    sensor_value_t sample = { 0, 0, false, false };
    app_measure_t meas;

    (void)parameter;

    while (1)
    {
        /* GX1832 温度：非阻塞状态机，约 800 ms 后由后续调用读回 */
        (void)sensor_temp_update();

        if (sensor_read(&sample, param_get(), SENSOR_READY_TIMEOUT_MS) == SENSOR_OK)
        {
            app_measure_update(&sample, param_get(), &meas);
        }
        else
        {
            app_measure_mark_invalid(&meas);
        }

        /* meas 只用于刷新 app_measure 内部快照（日志服务读取） */
        (void)meas;

        rt_thread_mdelay(APP_SAMPLE_PERIOD_MS);
    }
}

/**
* @brief  菜单线程：周期推进菜单、485 拟合与日志服务
*/
static void menu_thread_entry(void *parameter)
{
    (void)parameter;

    for (;;)
    {
        app_menu_service();
        rt_thread_mdelay(MENU_THREAD_PERIOD_MS);
    }
}

/**
* @brief  485 线程：按 app_modbus_service() 返回的等待时间轮询处理
*/
static void modbus_thread_entry(void *parameter)
{
    rt_uint32_t wait_ms;

    (void)parameter;

    for (;;)
    {
        wait_ms = app_modbus_service();
        if (wait_ms > 0U)
        {
            rt_thread_mdelay((rt_int32_t)wait_ms);
        }
    }
}

/**
* @brief  打印启动横幅与上次复位原因
*/
static void boot_info_print(void)
{
    uint16_t reset_flags;

    rt_kprintf("\r\n===== CIU32F032x8 RT-Thread Nano template =====\r\n");

    if (std_rcc_get_reset_flag(RCC_RESET_FLAG_IWDG))
    {
        rt_kprintf("!!! last reset by IWDG (watchdog timeout)\r\n");
    }

    /* 读后即清前先快照全部标志（RCC->CSR2 原值；std_rcc_get_reset_flag 只返回 bool） */
    reset_flags = (uint16_t)((RCC->CSR2 & RCC_RESET_FLAG_ALL) >> RCC_CSR2_PVD_RSTF_POS);
    std_rcc_clear_reset_flags();
    rt_kprintf("reset flags: 0x%04X\r\n", (unsigned int)reset_flags);
}

/**
* @brief  初始化按键、RS485、显示与 PVD
*/
static void board_resources_init(void)
{
    bsp_key_init();

    /* 方向脚 + UART2：默认接收态、9600-8N1；从站配置在 param_init() 后由 app_modbus_init() 应用 */
    bsp_rs485_init();

    /* 显示后端由 DPS_DISPLAY_PANEL 在编译期选择 */
    if (display_init(DISPLAY_DEFAULT_OPS) != RT_EOK)
    {
        rt_kprintf("!!! display init failed: %s\r\n", DISPLAY_DEFAULT_OPS->name);
    }
    else
    {
        rt_kprintf("display: %s ready\r\n", display_name());
    }

    /* PVD 中断会关闭 LCD 偏压/背光，必须在显示初始化之后使能 */
    pvd_init();

#if DPS_DISPLAY_SELFTEST
    display_test_pattern();
#endif
}

/**
* @brief  初始化压力/温度传感器与参数
* @note   sensor_temp_init() 必须在 sensor_init() 之后（后者会清空温度状态）。
*/
static void measurement_init(void)
{
    if (sensor_init(SENSOR_DEFAULT_OPS) != SENSOR_OK)
    {
        rt_kprintf("!!! sensor init failed: %s\r\n", SENSOR_DEFAULT_OPS->name);
    }
    else
    {
        rt_kprintf("sensor: %s ready\r\n", SENSOR_DEFAULT_OPS->name);
    }

    /* GX1832 单总线温度（PA3），供曲面模型使用 */
    sensor_temp_init();
    rt_kprintf("temp: GX1832 on PA3 (1-Wire) ready\r\n");

    /* 参数从 Flash A/B 双槽加载，无合法记录时用默认值 */
    if (param_init() != PARAM_OK)
    {
        rt_kprintf("!!! param init failed, running with defaults\r\n");
    }
}

/**
* @brief  初始化 Modbus、菜单与日志（只准备状态，不建线程）
*/
static void application_init(void)
{
    /* 依赖 bsp_rs485_init() 与 param_init() */
    app_modbus_init();

#if DPS_USING_SENSOR_FIT && DPS_USING_CAL_SELFTEST
    sensor_cal_selftest();
    app_cal_selftest();
#endif

    app_menu_init();

    if (app_log_init() != RT_EOK)
    {
        rt_kprintf("!!! log init failed\r\n");
    }
}

/**
* @brief  静态创建并启动一个应用线程
*/
static void app_thread_start(struct rt_thread *thread, const char *name,
                             void (*entry)(void *), rt_uint8_t *stack,
                             rt_uint32_t stack_size, rt_uint8_t priority)
{
    rt_err_t err;

    err = rt_thread_init(thread, name, entry, RT_NULL, stack, stack_size,
                         priority, APP_THREAD_TIMESLICE);
    if (RT_EOK != err)
    {
        rt_kprintf("!!! %s thread init failed: %d\r\n", name, (int)err);
        return;
    }

    rt_thread_startup(thread);
    rt_kprintf("%s thread started\r\n", name);
}

/**
* @brief  启动全部应用线程（菜单、485、测量）
*/
static void app_threads_start(void)
{
    app_thread_start(&menu_thread, "menu",
                     menu_thread_entry, menu_stack, sizeof(menu_stack),
                     MENU_THREAD_PRIORITY);

    app_thread_start(&modbus_thread, "modbus",
                     modbus_thread_entry, modbus_stack, sizeof(modbus_stack),
                     MODBUS_THREAD_PRIORITY);

    app_thread_start(&measure_thread, "measure",
                     measure_thread_entry, measure_stack, sizeof(measure_stack),
                     MEASURE_THREAD_PRIORITY);
}

/**
* @brief  应用入口：按依赖顺序初始化后启动各线程
*/
int main(void)
{
    /* IWDG 已在 rt_hw_board_init() 中启动，由空闲线程钩子喂狗 */
    rt_thread_idle_sethook(idle_hook_feed_iwdg);

    boot_info_print();
    board_resources_init();
    measurement_init();
    application_init();

    rt_kprintf("board: keys/sensor/param/rs485/menu/log initialized\r\n");
    app_threads_start();

    /* 主线程保活：必须让出 CPU 让 idle 喂狗，不得返回 */
    for (;;)
    {
        rt_thread_mdelay(1000);
    }
}

