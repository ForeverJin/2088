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

// <o>main 线程栈大小 <1-4086>
//  <i>默认: 512
//  <i>main 会调用 bsp_seg_init/app_menu_init/param_init；链接器 callgraph 实测
//  <i>最深调用链约 248 B，取 384 B 留余量（256 B 只剩几字节，风险过高）。
#define RT_MAIN_THREAD_STACK_SIZE     384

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
// <c1>ADC 原始值显示（临时调试）
// <i>1：数码管显示 HX710B 原始值的后 4 位（十进制，含前导 0），参数菜单线程不启动
// <i>0：正常固件（数码管显示压力/重量，菜单可用）
#define DPS_USING_ADC_RAW_DISPLAY 0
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
//  <i>static数组，直接占用RAM；最长打印行约44字符
#define RT_CONSOLEBUF_SIZE          64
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
