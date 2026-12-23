/* RT-Thread Nano 配置文件（CIU32F032x8 模板工程） */

#ifndef __RTTHREAD_CFG_H__
#define __RTTHREAD_CFG_H__

// <<< Use Configuration Wizard in Context Menu >>>

// <h>基本配置
// <o>线程优先级最大值 <8-256>
//  <i>默认: 32
//  <i>本工程只用到 6 级（main=2，menu=3，measure=4，modbus=5，idle=7），
//  <i>取 8 可把 rt_thread_priority_table 从 256 B 降到 64 B。
//  <i>注意：main 线程优先级由内核按 RT_THREAD_PRIORITY_MAX/3 自动计算。
#define RT_THREAD_PRIORITY_MAX  8
// <o>OS tick 频率（每秒）
//  <i>默认: 1000   (1ms)
#define RT_TICK_PER_SECOND  1000
// <o>CPU 架构数据访问对齐大小
//  <i>默认: 4
#define RT_ALIGN_SIZE   4
// <o>内核对象名字最大长度 <2-16>
//  <i>默认: 8
#define RT_NAME_MAX    8
// <c1>使用 RT-Thread 组件初始化
//#define RT_USING_COMPONENTS_INIT
// </c>

#define RT_USING_USER_MAIN

// <c1>使用libc（stdint/stddef/stdarg头文件）
//  <i>ARMCC 必须有它，rtthread.h 里的 va_list 才成立
#define RT_USING_LIBC
// </c>

// <h>项目功能开关
// <c1>多点/温度补偿标定（曲面拟合）
// <i>固定为 1：压力换算只走 sensor_cal 曲面模型与 P96/P97 标定入口；
// <i>   三点标定（P99）与三点分段线性换算已删除，0 会触发 sensor.h 的 #error。
#define DPS_USING_SENSOR_FIT          1
// </c>
// <c1>标定算法自检（需要 DPS_USING_SENSOR_FIT=1）
// <i>1：main() 启动时用合成数据跑拟合/反解自检（sensor_cal_selftest + app_cal_selftest），结果打印到 RTT
// <i>注意：需要同时把 DPS_USING_LOG 设为 0（6 KB SRAM 不够两者并存）
#define DPS_USING_CAL_SELFTEST        0
// </c>
// <c1>压力 ADC 方案：JHM1400F（硬件 SPI1，唯一后端）
// <i>引脚固定为 PA4=CSB / PA5=SCK / PA6=MISO / PA7=MOSI（见 dps_board.h）
#ifndef DPS_SENSOR_JHM1400F
#define DPS_SENSOR_JHM1400F           1
#endif
// </c>
// <c1>JHM1400F 输出模式（仅 DPS_SENSOR_JHM1400F=1 时有效）
// <i>0：0xAD 原始电桥值（默认，进入本工程 P97/P96 标定）
// <i>1：0xAC 芯片 OTP 校准值（20 位 %FS，需先用久好软件完成 OTP 校准）
#ifndef DPS_JHM1400_USE_CAL
#define DPS_JHM1400_USE_CAL           0
#endif
// </c>
// <o>显示面板（编译期只编一块屏；display.h 据此导出 DISPLAY_DEFAULT_OPS）
// <i>0 = LCM59020 段码 LCD（HT1620 四线，当前硬件；引脚见 dps_board.h 的“段码屏”一节，
// <i>    D6~D8 已接线，但通用显示字段仍按 D1~D5 五位）
// <i>1 = ST7567 128×64 点阵屏（ZKYD-COG12864B-035 + u8g2；可编译链接，但 dps_board.h 的
// <i>    DPS_ST7567_* 引脚是占位值，上板前必须按点阵屏原理图核对）
// <i>EIDE 用工具栏的目标按钮切换：Target 2088 = 0，2088_ST7567 = 1（-D 覆盖本项）；Keil 直接改这里
// <0=>LCM59020 段码屏 <1=>ST7567 点阵屏
#ifndef DPS_DISPLAY_PANEL
#define DPS_DISPLAY_PANEL            (0)
#endif
/* 派生宏由选择器推出，不接受命令行 -D 覆盖（例如 EIDE 工程里残留的旧
 * -DDPS_DISPLAY_LCM59020=1）：先 #undef 再定义，宏未定义时 #undef 无副作用 */
#undef DPS_DISPLAY_LCM59020
#define DPS_DISPLAY_LCM59020         (DPS_DISPLAY_PANEL == 0)
#undef DPS_DISPLAY_ST7567
#define DPS_DISPLAY_ST7567           (DPS_DISPLAY_PANEL == 1)
// <c1>显示自检
// <i>1：main() 启动时通过通用 display API 按后端位数显示 1..N + 全部图标/单位/半量程刻度
#define DPS_DISPLAY_SELFTEST          0
// </c>
// <c1>RS485 / Modbus RTU 从站（app_modbus.c）
// <i>1：编译 485 线程、Modbus 引擎与 485 标定前端（需要 DPS_USING_SENSOR_FIT=1）
// <i>0：整体剔除（bsp_rs485 的 UART2 驱动仍保留，只是没人用）
// <i>从站地址/波特率/校验复用菜单参数：Adr=地址 1~247，bot=0:1200 … 3:9600 … 7:115200，
// <i>Pty=0:NONE 1:EVEN 2:ODD（8 数据位）
#define DPS_USING_RS485               1
// </c>
// <c1>Modbus 协议引擎自检
// <i>1：启动时向 app_modbus_handle() 灌合成帧，检查读写/异常/广播/坏 CRC，结果打印到 RTT
// <i>注意：需要同时把 DPS_USING_LOG 设为 0（自检构建的 main 栈 640 B，避免与日志服务争 SRAM），
// <i>      app_modbus.c 对 SELFTEST=1 && LOG=1 有 #error 保护
#define DPS_MODBUS_SELFTEST           0
// </c>
// </h>

// <o>main 线程栈大小 <1-4086>
//  <i>默认: 512
//  <i>main 会调用 bsp_key_init/app_menu_init/param_init；链接器 callgraph 实测
//  <i>最深调用链 284 B，加中断栈帧与上下文保存的 64 B，取 384 B 留余量。
//  <i>开启标定自检时调用链含软浮点：main → sensor_cal_selftest → sensor_cal_fit_auto
//  <i>→ cal_fit_stage1 实测 788 B，加 64 B 后取 896 B（原来的 512 B 不够，会覆盖栈下方的内存）。
//  <i>开启 Modbus 自检时 main → app_modbus_init → app_modbus_selftest → … 实测 540 B，取 640 B。
#if DPS_USING_CAL_SELFTEST
#define RT_MAIN_THREAD_STACK_SIZE     896
#elif defined(DPS_MODBUS_SELFTEST) && (DPS_MODBUS_SELFTEST != 0)
#define RT_MAIN_THREAD_STACK_SIZE     640
#else
#define RT_MAIN_THREAD_STACK_SIZE     384
#endif

// <o>idle 线程栈大小（RT-Thread线程，非中断栈；当前idle钩子仅喂IWDG，128 与上游单核默认一致）
#define IDLE_THREAD_STACK_SIZE        128

// </h>

// <h>调试配置
// <c1>内核调试配置
//#define RT_DEBUG
// </c>
// <o>组件初始化调试配置 <0-1>
//  <i>默认: 0
#define RT_DEBUG_INIT 0
// <c1>线程栈溢出检测
//#define RT_USING_OVERFLOW_CHECK
// </c>
// </h>

// <h>钩子函数配置
// <c1>系统钩子
//#define RT_USING_HOOK
// </c>
// <c1>空闲线程钩子
// <i>打开后rtthread.h才声明rt_thread_idle_sethook；main()用钩子喂IWDG
#define RT_USING_IDLE_HOOK
// </c>
// </h>

// <e>软件定时器配置
#define RT_USING_TIMER_SOFT         0
#if RT_USING_TIMER_SOFT == 0
    #undef RT_USING_TIMER_SOFT
#endif
// <o>定时器线程优先级 <0-31>
#define RT_TIMER_THREAD_PRIO        4
// <o>定时器线程栈大小 <0-8192>
#define RT_TIMER_THREAD_STACK_SIZE  512
// </e>

// <h>IPC(线程间通信)配置
// <i>当前活动代码只用互斥量（param.c 的落盘锁）；信号量/邮箱/消息队列没有任何调用。
// <i>关闭它们可把内核对象表 _object_container 从 6 项降到 3 项（96 B→48 B），
// <i>同时省掉 ipc.c 里对应的 Flash。以后恢复 cs1237.c 等用到信号量的模块时要重新打开。
// <i>无 heap，只能用静态对象：rt_mutex_init；不能用 rt_mutex_create/delete。
// <c1>使用信号量
//#define RT_USING_SEMAPHORE
// </c>
// <c1>使用互斥量
#define RT_USING_MUTEX
// </c>
// <c1>使用事件
// <i>本工程不使用事件（只用互斥量）；关闭后每个 TCB 少 8 B（6 KB SRAM 很紧）
//#define RT_USING_EVENT
// </c>
// <c1>使用邮箱
//#define RT_USING_MAILBOX
// </c>
// <c1>使用消息队列
//#define RT_USING_MESSAGEQUEUE
// </c>
// </h>

// <h>内存管理配置
// <i>无堆模式：线程全部用 rt_thread_init 静态创建（TCB/栈为静态数组），
// <i>不能使用 rt_thread_create/rt_malloc；需要堆时打开下面两项，
// <i>board.c 里的内核堆初始化代码会自动生效
// <c1>动态堆管理（小内存算法）
//#define RT_USING_HEAP
//#define RT_USING_SMALL_MEM
//#define RT_USING_SMALL_MEM_AS_HEAP
// </c>
// <c1>使用小体积内核
//#define RT_USING_TINY_SIZE
// </c>
// </h>

// <h>控制台配置
// <c1>使用控制台（rt_kprintf）
#define RT_USING_CONSOLE
// </c>
// <o>控制台缓冲区大小 <1-1024>
//  <i>static数组，直接占用RAM；最长打印行约70字符（日志行加了温度 T=）
#define RT_CONSOLEBUF_SIZE          96
// <c1>调试输出走SEGGER RTT（J-Link读取）
// <i>1：系统日志/调试/故障打印全部走RTT通道0（需要接J-Link才看得到）
// <i>0：RTT整体编译剔除，无任何控制台输出，镜像最小
#define DPS_USING_RTT             1
// </c>
// <c1>日志服务（app_log.c）
// <i>1：编译日志服务，菜单线程每轮调用，每 500 ms 向 RTT 通道 0 打印一行状态；
// <i>   还要求 DPS_USING_RTT=1 才真正轮询/打印
// <i>0：日志服务整体剔除（静态缓冲、命令解析、状态行都不编译，不占 RAM/Flash）
// <i>运行期可用RTT下行命令 "log on"/"log off" 开关
#define DPS_USING_LOG             1
// </c>
// </h>

// <h>设备配置
// <c1>使用设备框架
//#define RT_USING_DEVICE
// </c>
// </h>

// <<< end of configuration section >>>

#endif
