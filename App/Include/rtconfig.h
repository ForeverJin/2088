/* RT-Thread Nano 配置文件（CIU32F032x8 模板工程） */

#ifndef __RTTHREAD_CFG_H__
#define __RTTHREAD_CFG_H__

// <<< Use Configuration Wizard in Context Menu >>>

// <h>基本配置
// <o>线程优先级最大值 <8-256>
//  <i>默认: 32
#define RT_THREAD_PRIORITY_MAX  32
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
// <i>0：三点分段线性（默认，行为与旧版一致）
// <i>1：启用 sensor_cal 曲面模型与 P96/P97 标定；模型无效时回退三点，
// <i>   n>1 的模型在温度失效时按标定温度范围的中心换算（不回退三点）
#define DPS_USING_SENSOR_FIT          1
// </c>
// <c1>标定算法自检（需要 DPS_USING_SENSOR_FIT=1）
// <i>1：main() 启动时用合成数据跑拟合/反解自检（sensor_cal_selftest + app_cal_selftest），结果打印到 RTT
// <i>注意：需要同时把 DPS_USING_LOG 设为 0（6 KB SRAM 不够两者并存）
#define DPS_USING_CAL_SELFTEST        0
// </c>
// <c1>显示方案：LCM59020 段码 LCD（HT1620 三线，第一版硬件）
// <i>EIDE 的两个 Target 用 -D 覆盖本项；没有外部定义时默认 LCM59020
#ifndef DPS_DISPLAY_LCM59020
#define DPS_DISPLAY_LCM59020          1
#endif
// </c>
// <c1>显示方案：ZKYD-COG12864B-035 图形 LCD（ST7567 4-SPI + 硬件 SPI2 + u8g2，第二版）
// <i>第二版引脚在 dps_board.h 中仍是占位，待原理图确认；与上一项必须且只能选一个
#ifndef DPS_DISPLAY_ST7567
#define DPS_DISPLAY_ST7567            0
#endif
// </c>
// <c1>显示自检
// <i>1：main() 启动时通过通用 display API 显示 12345678 + 全部图标/单位/半量程刻度
#define DPS_DISPLAY_SELFTEST          0
// </c>
// </h>

// <o>main 线程栈大小 <1-4086>
//  <i>默认: 512
//  <i>main 会调用 bsp_key_init/app_menu_init/param_init；链接器 callgraph 实测
//  <i>最深调用链 260 B，加中断栈帧与上下文保存的 64 B，取 384 B 留余量。
//  <i>开启标定自检时调用链含软浮点：main → sensor_cal_selftest → sensor_cal_fit_auto
//  <i>→ cal_fit_stage1 实测 788 B，加 64 B 后取 896 B（原来的 512 B 不够，会覆盖栈下方的内存）。
#if DPS_USING_CAL_SELFTEST
#define RT_MAIN_THREAD_STACK_SIZE     896
#else
#define RT_MAIN_THREAD_STACK_SIZE     384
#endif

// <o>idle 线程栈大小（RT-Thread线程，非中断栈；当前idle钩子仅喂IWDG，192够用）
#define IDLE_THREAD_STACK_SIZE        192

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
// <i>已启用；ipc.c 已登记到 uvprojx 与 eide.yml 的 RT-Thread 分组。
// <i>无 heap，只能用静态对象：rt_sem_init/rt_mutex_init/rt_event_init/rt_mb_init/rt_mq_init，
// <i>不能用对应的 *_create/*_delete（整段被 RT_USING_HEAP 包住）。
// <i>不用哪类就注释掉，可省 Flash；ENABLE 后需重新编译。
// <c1>使用信号量
#define RT_USING_SEMAPHORE
// </c>
// <c1>使用互斥量
#define RT_USING_MUTEX
// </c>
// <c1>使用事件
#define RT_USING_EVENT
// </c>
// <c1>使用邮箱
#define RT_USING_MAILBOX
// </c>
// <c1>使用消息队列
#define RT_USING_MESSAGEQUEUE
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
// <c1>日志线程（app_log.c）
// <i>1：编译日志线程，每秒向RTT通道0打印一行状态；还要求 DPS_USING_RTT=1 才会真正创建线程
// <i>0：日志线程整体剔除（模块退化为空实现，不占栈）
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
