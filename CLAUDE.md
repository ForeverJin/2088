# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目定位

**Digital Pressure Switch** 项目的起始固件工程，目标器件为 **CIU32F032x8**（CEC 华大，Cortex-M0+，无 FPU，64 KB Flash / 6 KB SRAM），内核为 **RT-Thread Nano v4.1.1**，控制台为 **SEGGER RTT**。

工程目前**只包含基础设施**：内核移植层、系统时钟、IWDG、SysTick 节拍、RTT 控制台、HardFault 打印和一个静态线程示例，**不含任何产品业务代码**（雷达、滤波、Modbus、参数存储、RS485、日志线程等尚未加入）。后续业务从这份基线开始增量开发，而不是在其他工程上裁剪。

下文所有路径均相对本目录（当前工程根）；官方资料在同级目录。

## 外设开发：优先查数据手册和 SDK（强制）

实现或调试任何外设之前，先查工程根**同级目录**下的官方资料，不要凭记忆、也不要按 STM32/GD32 的习惯猜寄存器：

- `../DOC/CIU32F032x6x8数据手册_V1.5.md` —— 数据手册（43 页 PDF 完整转换）：引脚分配与复用、电气参数、封装。查引脚、复用功能、电压/电流上限、封装以它为准。
- `../CIU32F032_STDLib_V1.0.1/CIU32F032 STD用户手册.chm` —— STD 库与寄存器级用户手册，查外设寄存器位定义、时钟源、时序和工作模式。
- `../CIU32F032_STDLib_V1.0.1/Drivers/Lib/{Include,Source}/std_*.{h,c}` —— 厂商 STD 驱动源码，是本工程 `Drivers/Lib/` 的上游原件。调用前先读 API 声明与实现，确认参数含义、中断/状态标志的清除顺序。
- `../CIU32F032_STDLib_V1.0.1/Projects/<外设>/<案例>/` —— 每个外设都有可编译的官方示例，覆盖轮询、中断、DMA、Stop 唤醒等用法（目录按 ADC、COMP、CRC、DMA、EXTI、FLASH、GPIO、I2C、IRTIM、IWDG、LPTIM、LPUART、PMU、RCC、RTC、SPI、TIM、UART 分类）。新外设优先从最接近的案例改，而不是从零写。

推荐工作顺序：

1. 在数据手册 / 用户手册确认外设章节与引脚复用；
2. 在 `std_*.h` 找 API，必要时读 `std_*.c` 看寄存器操作顺序；
3. 打开 `Projects/` 下最接近的示例，核对时钟使能、GPIO 复用、NVIC、DMA、低功耗配置；
4. 按本工程约定移植到 `common.c` / `interrupts.c`（无堆、静态线程、阻塞等待）。

注意：CIU32F032 的寄存器名和外设命名（如 LPUART、IRTIM、COMP）与 STM32/GD32 不同，不要直接套用其它 MCU 的代码。资料冲突时：电气/引脚参数以数据手册为准，API 行为以 SDK 实现为准，并在代码注释中记录差异。

## 构建与烧录

两套并行的构建系统编译同一份源码，**必须保持同步**。

| 系统 | 工程文件 | 产物 |
|---|---|---|
| Keil MDK（AC5 + MicroLib，C99，`--split_sections`） | `App/MDK/DigitalPressureSwitch.uvprojx` | `App/MDK/Objects/DigitalPressureSwitch.axf|hex` |
| EIDE（VS Code） | `eide/.eide/eide.yml` | `eide/build/DigitalPressureSwitch/DigitalPressureSwitch.axf|hex` |

**Keil 命令行构建**

```bash
cd "App/MDK"
"D:/keil_stm32/UV4/UV4.exe" -b DigitalPressureSwitch.uvprojx -j0 -o build_log.txt
```

成功判据：退出码 0，且 `build_log.txt` 中出现 `0 Error(s)`。

**Keil 命令行烧录**

```bash
cd "App/MDK"
"D:/keil_stm32/UV4/UV4.exe" -f DigitalPressureSwitch.uvprojx -j0 -o flash_log.txt
```

成功判据：日志以 `Erase Done. Programming Done. Verify OK` 结束。

**EIDE 构建/烧录**：用 VS Code 打开 `eide/DigitalPressureSwitch.code-workspace`，执行预定义任务 `build`、`flash`、`build and flash`、`rebuild`、`clean`（定义在 `eide/.vscode/tasks.json`，内部转调 EIDE 命令）。本机没有独立的 EIDE 命令行程序，EIDE 构建只能从 VS Code 驱动。器件包已随仓库放在 `eide/.pack/` 与 `eide/.cmsis/` 下，无需联网安装。

**测试**：工程没有测试框架，也没有自动化测试。验证方式是编译干净 + 在目标板上通过 RTT 观察行为。参考基线（`DPS_USING_RTT=0`）为 `Code=6968 RO=624 RW=92 ZI=2044`（约 7.5 KB Flash / 2.1 KB SRAM），体积明显偏离该值即为有效的回归信号。

## 新增源文件的登记——最常见的链接错误

每个新增的 `.c` 文件必须在**两处**登记：

1. `App/MDK/DigitalPressureSwitch.uvprojx`（加入对应分组）
2. `eide/.eide/eide.yml`（加入 `virtualFolder`）

只改一处，另一套构建就会报 `L6218E: Undefined symbol`。注意 `eide.yml` 的 `srcDirs` 为空数组，**只有显式列在 `virtualFolder` 里的文件才会被编译**——把文件丢进源码目录本身不起作用。

EIDE 的坑：从外部编辑 `eide.yml` 后，构建前必须 **Reload Window**（或重新打开工程），否则 EIDE 会用内存里的旧工程覆盖 YAML，把外部加的条目丢掉。通过 EIDE 界面添加最稳妥。

## 运行时架构

启动链：

```
startup.s  →  SystemInit (Drivers/CMSIS/Device/system.c)  →  rtthread_startup()
           →  rt_hw_board_init()（App/Source/board.c）     →  main()（App/Source/main.c）
```

`rt_hw_board_init()` 的顺序是刻意安排的，不可随意调整：

1. `iwdg_init()` —— 看门狗最先启动（约 4.1 s 超时），使后续任何初始化死等都能被复位救回
2. `system_clock_config()` —— RCH 48 MHz
3. `SysTick_Config(SystemCoreClock / RT_TICK_PER_SECOND)` —— 1 ms 节拍（`RT_TICK_PER_SECOND == 1000`）
4. 控制台 / 堆初始化（仅当打开 `RT_USING_HEAP` 时才初始化堆）

时钟细节：AHB 与 APB 均不分频，因此 PCLK = 48 MHz。**LPUART1 是例外**——它的内核时钟是 RCH 经预分频（常用 /2 ≈ 24 MHz），而 UART1/UART2 直接使用 PCLK。两者的波特率配置不能互相照抄。

### 无堆、静态线程模型

`RT_USING_HEAP` **关闭**，`rt_thread_create()` 与 `rt_malloc()` 都不可用。线程必须用 `rt_thread_init()` 配静态 TCB 和静态栈数组创建；`main.c` 文件尾有可直接复制的模板。预算上每个 TCB 实测 120 B，每个线程栈 256–512 B 起步（一次 `rt_kprintf` 约占用 90–150 B 栈深）。

所有等待必须使用阻塞接口（`rt_thread_mdelay`、`rt_sem_take` 等）。任何线程如果裸自旋等标志、始终不让出 CPU，就会饿死 idle 线程。

### 看门狗与故障恢复

- **IWDG** 在 `rt_hw_board_init()` 中最先启动，之后无法停止，只能靠复位。由 `main()` 注册的空闲线程钩子（`rt_thread_idle_sethook`）喂狗。idle 一旦被饿死（任何线程永久阻塞），芯片约 4.1 s 后复位。调试 halt 是安全的：`iwdg_init()` 使能了 DBG 冻结，核停止时 IWDG 停止计数。
- **HardFault**：`App/Source/interrupts.c` 强定义覆盖了 `rt_hw_hard_fault_exception()`（libcpu 中是弱定义）。它用裸 RTT 输出压栈现场，不依赖内核或 `rt_kprintf`；通过 PSP 与 MSP 的区分（`context_rvds.S` 按 `EXC_RETURN` bit2 选择）判断是线程上下文还是中断上下文，打印后死循环等 IWDG 复位。Cortex-M0+ 没有 CFSR/HFSR，只能给出压栈寄存器现场。
- **复位原因**：`main()` 会快照并清除 `RCC->CSR2` 的复位标志（bit0=PVD、bit1=LOCKUP、bit3=NRST、bit4=POR、bit5=SW、bit6=IWDG）并打印。必须直接读寄存器原值：`std_rcc_get_reset_flag()` 返回 bool，拿不到完整信息。

## 控制台 / RTT 门控

`App/Include/rtconfig.h` 中的 `DPS_USING_RTT` 是唯一开关：

- `0`（默认）—— RTT 整体编译剔除；`rt_kprintf` 格式化后丢弃；镜像最小。
- `1` —— 系统日志、调试输出、HardFault 现场全部走 **RTT 通道 0**，用 J-Link RTT Viewer 或同类工具读取。需要接 J-Link。

应用代码必须包含 `App/Include/dps_rtt.h`（它按相对路径引入 `SEGGER_RTT.h`，因而在 MDK 和 EIDE 下都不依赖 include path 配置）。**不要**直接 `#include "SEGGER_RTT.h"`。

## 源码布局与职责

- `App/Source/` —— `main.c`（入口、复位原因、示例线程）、`board.c`（RT-Thread 板级移植：SysTick、`rt_hw_board_init`、控制台输出）、`common.c`（系统时钟、IWDG，以及后续外设初始化）、`interrupts.c`（NMI/SVC 与强定义的 HardFault 处理）
- `App/Include/` —— `rtconfig.h`（内核配置）、`common.h`、`main.h`、`interrupts.h`、`dps_rtt.h`
- `Drivers/` —— 厂商 STD 库：头文件在 `Drivers/Lib/Include/std_*.h`，源文件在 `Drivers/Lib/Source/std_*.c`（18 个全部编入两套工程，链接器会丢弃未引用函数），CMSIS 内核/器件文件在 `Drivers/CMSIS/`。本目录是 `../CIU32F032_STDLib_V1.0.1/Drivers/` 的副本，升级驱动时从上游同步，并保持两套工程文件登记一致
- `rtthread-nano/` —— RT-Thread Nano 源码子集；**只有两套工程文件里列出的文件会被编译**（不是整棵树）
- `segger-rtt/` —— SEGGER RTT v6.73b
- `eide/` —— EIDE 工程、随仓库携带的器件包（`.pack/`、`.cmsis/`）、VS Code 工作区与任务
- `App/MDK/startup.s` —— 两套构建系统共用；`Stack_Size = 0x200`（512 B，MSP，仅供中断/异常使用），`Heap_Size = 0`

## 扩展固件时的约定

- **外设资料**：任何外设实现前，先按上一节查数据手册、用户手册和 SDK 示例；不要凭记忆写寄存器，也不要照搬其它 MCU 的代码。
- **外设初始化**：在 `common.c` 实现 `xxx_init()`，在 `common.h` 声明，在 `main()` 里按依赖顺序调用。NVIC 的优先级与使能放在 `main()` 中、开中断之前。
- **中断服务程序**：在 `interrupts.c` 实现，在 `interrupts.h` 声明。
- **绝不定义** `PendSV_Handler`、`SysTick_Handler`、`HardFault_Handler` —— 它们分别由 `rtthread-nano/.../context_rvds.S` 与 `App/Source/board.c` 提供，重复定义是链接错误。
- **不要关闭** `RT_USING_LIBC`（armcc 下 `rtthread.h` 的 `va_list` 依赖它）和 `RT_USING_IDLE_HOOK`（`rt_thread_idle_sethook` 的声明来源，喂狗依赖它）。
- **启用 IPC**（信号量/互斥量/事件/邮箱/消息队列）：在 `rtconfig.h` 打开对应宏，**同时**把 `rtthread-nano/rt-thread/src/ipc.c` 加进两套工程文件。
- **代码风格**：`.clang-format` 位于 `eide/` —— Microsoft 基础风格，4 空格缩进，不用 Tab，不限列宽，Linux 大括号风格，case 标签缩进，连续赋值对齐。沿用现有的分节注释风格（`/*---- includes ----*/`、Doxygen `@brief/@param/@retval/@note` 文件头）。

## 硬件 / 调试备注

- 调试器为 J-Link，在 `DigitalPressureSwitch.uvoptx` 中选中 `Segger\JL2CM3.dll`；该文件带有探针序列号（`-U<serial>`）。换探针时在 Keil 的 Options → Debug → Settings 里重新选一次。
- J-Link Commander 的 `connect`/`loadfile` 会复位目标且常常留下 halt；此后如果 RS485/串口无输出，先执行 `r` 再 `g`。
- Keil 下载只擦除被编程的扇区，参数页（如有）会保留；要清参数需整片擦除。
