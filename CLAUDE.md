# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目定位

**2088** 的固件工程，目标器件 **CIU32F032x8**（CEC 华大，Cortex-M0+，无 FPU，64 KB Flash / 6 KB SRAM），内核 **RT-Thread Nano v4.1.1**，控制台为 **SEGGER RTT**。

当前已实现：RT-Thread Nano 移植（时钟/IWDG/SysTick/RTT/HardFault）、板级 I/O、分层显示（LCM59020 段码后端已实现，ST7567 图形后端已用 u8g2 实现，菜单尚未接入）、CS1237 采集与传感器抽象（三点换算 + 可选曲面拟合）、PT100 温度采集（MCU ADC + 电阻分压 + IEC 60751 阻值表）、标定接口层 `app_cal`（会话、校验、稳定采集、拟合、提交；按键菜单与以后的 485 共用）与 P96 温度补偿标定、P1～P18 Flash 持久化、参数菜单（操作结果经 RTT 日志反馈）、测量/检测报警、日志线程。各层职责与关键约定见下文对应章节。

**尚未实现**：Modbus/RS485 等产品业务。

资料位置（工程根同级目录，不是仓库内）：

- `../CIU32F032_STDLib_V1.0.1/CIU32F032 STD用户手册.chm` —— 寄存器级手册
- `../CIU32F032_STDLib_V1.0.1/Drivers/Lib/{Include,Source}/std_*.{h,c}` —— 厂商 STD 驱动源码（本工程 `Drivers/Lib/` 的上游原件）
- `../CIU32F032_STDLib_V1.0.1/Projects/<外设>/<案例>/` —— 每个外设的可编译官方示例
- `../DOC/CS1237_ADC_规格书.md` —— 当前压力 ADC 的用户手册（时序、命令字、寄存器位定义）
- `../DOC/HT1620_HT1620G.md`、`../DOC/LCM59020_段码排布说明.md` —— 第一版段码显示的控制器/玻璃资料（见 `display_lcm59020.c` / `ht1620.c`）；`../DOC/ZKYD-COG12864B-035.md` —— 第二版 ST7567 128×64 图形屏资料（见 `display_st7567.c`）；`参考/u8g2-master/` —— 第二版使用的 u8g2 上游源码（已裁剪最小子集到 `App/u8g2/`）

> 原工程的 `../DOC/硬件连接说明.md`、`../DOC/产品需求说明.md`、`../DOC/CIU32F032x6x8数据手册_V1.5.md`、`../DOC/多点标定与温度补偿算法.md` **未随新工程保留**。`dps_board.h` 的引脚/有效电平、`param.h` 的参数定义目前只能从代码注释反推；若补回这些文档，请同步更新本节及正文引用。

仓库内 `README.md`（构建/使用说明）与 `architecture.md`（架构拆解）可作背景阅读，但部分内容已落后于代码，**不要直接引用其中的数字**：README 仍写 `DPS_USING_RTT` 默认 0（现为 1）、参数布局 v3（现为 v4）、CS1237 迁移前的体积基线，并保留数码管/`bsp_seg_*`/`app_menu_set_normal_value()`/HX710B 的历史段落。与代码冲突时一律以代码为准。

## 外设开发：先查数据手册和 SDK（强制）

实现或调试任何外设之前，先查官方资料，不要凭记忆、也不要按 STM32/GD32 的习惯猜寄存器：

- `../CIU32F032_STDLib_V1.0.1/Drivers/Lib/{Include,Source}/std_*.{h,c}` —— 厂商 STD 驱动源码，是本工程 `Drivers/Lib/` 的上游原件。调用前先读 API 声明与实现，确认参数含义、中断/状态标志的清除顺序。
- `../CIU32F032_STDLib_V1.0.1/Projects/<外设>/<案例>/` —— 每个外设都有可编译的官方示例（ADC、COMP、CRC、DMA、EXTI、FLASH、GPIO、I2C、IRTIM、IWDG、LPTIM、LPUART、PMU、RCC、RTC、SPI、TIM、UART）。新外设从最接近的案例改，不要从零写。

推荐顺序：数据手册确认引脚/电气 → `std_*.h` 找 API，必要时读 `std_*.c` 看寄存器操作顺序 → 对照 `Projects/` 示例核对时钟使能、GPIO 复用、NVIC、DMA、低功耗 → 按本工程约定移植（无堆、静态线程、阻塞等待）。

CIU32F032 的外设命名（LPUART、IRTIM、COMP）与 STM32/GD32 不同，不要套用其它 MCU 的代码。资料冲突时：电气/引脚参数以数据手册为准，API 行为以 SDK 实现为准，并在代码注释中记录差异。

## 构建与烧录

两套并行的构建系统编译同一份源码，**必须保持同步**。

| 系统 | 工程文件 | 产物 |
|---|---|---|
| Keil MDK（AC5 + MicroLib，C99，`--split_sections`） | `App/MDK/2088.uvprojx` | `App/MDK/Objects/2088.axf\|hex` |
| EIDE（VS Code） | `eide/.eide/eide.yml` 或 `App/MDK/.eide/eide.yml` | 对应 `eide/build/2088/` 或 `App/MDK/build/2088/` 下的 `2088.axf\|hex` |

**Keil 命令行构建**

```bash
cd "App/MDK"
"D:/keil_stm32/UV4/UV4.exe" -b 2088.uvprojx -j0 -o build_log.txt
```

成功判据：退出码 0，且 `build_log.txt` 中出现 `0 Error(s)`。

**Keil 命令行烧录**

```bash
cd "App/MDK"
"D:/keil_stm32/UV4/UV4.exe" -f 2088.uvprojx -j0 -o flash_log.txt
```

成功判据：日志以 `Erase Done. Programming Done. Verify OK` 结束。

**EIDE 构建/烧录**：本机没有独立的 EIDE 命令行程序，只能用 VS Code 打开工作区后执行预定义任务 `build`、`flash`、`build and flash`、`rebuild`、`clean`（定义在 `.vscode/tasks.json`）。器件包已随仓库放在 `eide/.pack/` 与 `eide/.cmsis/` 下，无需联网安装。

> **仓库里有两份 EIDE 工程**：`eide/.eide/eide.yml`（工作区 `eide/2088.code-workspace`，跟踪在仓库中，含随仓库携带的 `.pack/`、`.cmsis/`）和 `App/MDK/.eide/eide.yml`（工作区 `App/MDK/2088.code-workspace`，本地未跟踪，产物在 `App/MDK/build/2088/`，2026-11-26 已构建通过）。两份工程的 `virtualFolder` 相互独立，新增 `.c` 文件必须按**当前实际打开的工程**登记；不确定用哪份时两处都加，避免 `L6218E: Undefined symbol`。`App/MDK/.cmsis/` 是 EIDE 生成的器件缓存（大量文件），不要提交。

> **两个显示固件的 EIDE Target**：两份 EIDE 工程都配置了两个 Target：`2088`（LCM59020 段码屏）和 `2088_ST7567`（ST7567 点阵屏 + u8g2），区别只在 Target 的 `cppPreprocessAttrs.defineList`：
> ```
> 2088:         DPS_DISPLAY_LCM59020=1  DPS_DISPLAY_ST7567=0
> 2088_ST7567:  DPS_DISPLAY_LCM59020=0  DPS_DISPLAY_ST7567=1
> ```
> 切换方式：点击 EIDE 状态栏的 Target 名称，或项目视图右键 `Switch Target`，或运行 VS Code 任务 `显示固件: 切换 LCM59020 / ST7567`（`.vscode/tasks.json`，内部调用 EIDE 的 `_cl.eide.project.switchMode`）。切换后正常执行 `build` / `build and flash` 即可。`rtconfig.h` 里的两个宏用 `#ifndef` 包裹，所以 Target 的 `-D` 能覆盖头文件默认值；Keil 工程没有 `-D`，仍按 `rtconfig.h` 默认值（LCM59020），要出 ST7567 的 Keil 固件需手动改宏。
>
> EIDE 会把内存里的工程写回 `eide.yml`：**从外部编辑 YAML 后必须立刻 Reload Window**，否则新增的 Target/u8g2 组会被覆盖。`App/MDK/.eide/eide.yml` 曾出现过被 EIDE 覆盖、u8g2 组丢失的情况；如果发现该文件变短或没有 `u8g2`，以 `eide/.eide/eide.yml` 为准，或在 EIDE UI 里重新添加。

**测试**：工程没有测试框架，也没有自动化测试。验证方式是编译干净 + 在目标板上通过 RTT 观察行为（`DPS_USING_RTT=1` 编译后用 J-Link RTT Viewer / rtt 工具连通道 0）。标定算法另有两级自检：
- PC：`python tools/cal_surface_ref.py --synthetic`（默认模式，纯 Python，不依赖 numpy）；`python tools/cal_surface_ref.py --csv <file>` 读取 p,t,u 三列实测标定数据并输出拟合系数（与固件同口径）；板端 P96 标定结束时会逐点打印 `cal: p,t,u`，把整段 RTT 输出直接存成文件也能读；
- 板端：`DPS_USING_SENSOR_FIT=1`、`DPS_USING_CAL_SELFTEST=1`、`DPS_USING_LOG=0`（6 KB SRAM 限制；`sensor_cal.c` 对 `SELFTEST=1 && LOG=1` 有 `#error` 保护），启动后 RTT 应输出 `cal selftest: PASS ...`、`cal single: PASS ...`、`cal temp grid: PASS ...`、`cal api: PASS ...` 和 `cal bench ...`。自检构建的 main 栈是 896 B（调用链实测 788 B，512 B 不够）；
- 段码表：`python -I tools/lcd_map_check.py`（把 `display_lcm59020.c` 的映射与 `../DOC/LCM59020_段码排布说明.md` 逐格比对，当前 111 个单元全部一致）；
- 显示上板：把 `rtconfig.h` 的 `DPS_DISPLAY_SELFTEST` 设为 1，通用自检图应显示 `12345678`、MPa 单位、全部语义图标和半量程刻度；需要逐段核对时再调用 `lcm59020_test_pattern()`（点亮全部 X/S 符号）。第二版（`DPS_DISPLAY_ST7567=1`）自检应显示边框、`12345678`、MPa 和半量程刻度条；状态图标目前只保存状态、不画图形。

**体积基线**（2026-11-27 复测，已加入 P96 温度补偿标定与 `app_cal` 接口层；Keil 命令行构建，ST7567 与自检两行是临时改 `rtconfig.h` 的宏测得）：

| 配置 | Code | RO | RW | ZI | RAM 余量 |
|---|---|---|---|---|---|
| LCM59020 默认（`rtconfig.h` 当前值：RTT=1、LOG=1、FIT=1） | 36784 | 2316 | 316 | 5252 | 576 |
| ST7567 配置（`DPS_DISPLAY_ST7567=1`，其余同默认） | 41830 | 4586 | 340 | 5500 | 304 |
| 自检构建（FIT=1、SELFTEST=1、LOG=0，LCM59020） | 38052 | 2388 | 312 | 5520 | 312 |

RAM = RW + ZI，总共 6144 B。ST7567 配置只剩约 300 B：以后接 485 或菜单显示需要更多 RAM 时，可以把 `SENSOR_CAL_T_POINTS_MAX` 从 7 降到 4（网格省 96 B，需同步 PC 脚本上限），或发布版关掉日志线程和 RTT（省约 1.7 KB）。

**线程栈**：预算规则是 Keil `--callgraph` 的最大调用链深度 **+ 64 B**（中断栈帧 32 B 压在线程自己的 PSP 栈上，PendSV 再保存 r4-r11 的 32 B）+ 余量。2026-11-27 实测：

| 线程 | 配置的栈 | callgraph 最深 | 最深链 |
|---|---|---|---|
| 菜单 `menu`（FIT=1） | 768 | 604 | `menu_tcal_finish → app_cal_fit → sensor_cal_fit_auto → sensor_cal_fit → cal_fit_stage1 → cal_solve → 软浮点` |
| main（默认） | 384 | 260 | `main → app_menu_init → rt_kprintf` |
| main（自检构建） | 896 | 788 | `main → sensor_cal_selftest → sensor_cal_fit_auto → …` |
| 测量 `measure` | 512 | 364 | `sensor_read → sensor_raw_to_pressure → sensor_cal_eval → 软浮点` |
| 日志 `log` | 512 | 356 | `app_log_report → rt_snprintf` |

加入 P96/`app_cal` 之前的旧基线（2026-11-25；前两行 FIT=0 配置未受本次改动影响，可继续参考）：

| 配置 | Code | RO | RW | ZI |
|---|---|---|---|---|
| 最小构建（`DPS_USING_RTT=0`、`DPS_USING_SENSOR_FIT=0`） | 19724 | 1360 | 304 | 3328 |
| 默认构建（`DPS_USING_RTT=1`、`DPS_USING_LOG=1`、`DPS_USING_SENSOR_FIT=0`） | 21616 | 1360 | 308 | 5108 |
| LCM59020 配置（`DPS_DISPLAY_LCM59020=1` + FIT=1，其余同默认） | 28988 | 1684 | 316 | 5332 |
| ST7567 配置（`DPS_DISPLAY_ST7567=1` + FIT=1，u8g2 `_1` 页缓冲） | 34018 | 3954 | 340 | 5580 |

旧基线里 LCM59020 配置 SRAM 总占用 316+5332=5648 B（余约 496 B），ST7567 配置 340+5580=5920 B（余约 224 B），菜单线程栈 512 B、拟合链最深 484 B —— 512 B 按“+64 B”的规则其实已经不够，现已改为 768 B。显示栈（`display.c` + `display_lcm59020.c` + `ht1620.c`）在当前链接结果中约占 1.5 KB Flash；ST7567 配置额外约 5 KB Code / 2.3 KB RO / 272 B ZI（u8g2 核心 + 5×7 字体 + 128 B tile buffer）。u8g2 源文件在两套构建里都登记，未选中的后端靠 `--split_sections` + 链接器丢弃，LCM 版相对旧基线只增加约 68 B；若 LCM 版体积明显变大，先查是否丢了 split/remove。表中前两行是加入显示层前的数值，重测时以当前源码为准。明显偏离即为回归信号。

## 新增源文件的登记——最常见的链接错误

每个新增的 `.c` 文件必须在**两处**登记：

1. `App/MDK/2088.uvprojx`（加入对应分组）
2. 当前使用的 EIDE 工程（`eide/.eide/eide.yml`；若打开的是 `App/MDK/2088.code-workspace`，则是 `App/MDK/.eide/eide.yml`）的 `virtualFolder`

只改一处，另一套构建就会报 `L6218E: Undefined symbol`。注意 `eide.yml` 的 `srcDirs` 为空数组，**只有显式列在 `virtualFolder` 里的文件才会被编译**——把文件丢进源码目录本身不起作用。

u8g2 组（`App/u8g2/`，19 个 `.c`）已同时登记在 `2088.uvprojx` 和两份 `eide.yml`，include path 分别是 `..\u8g2` / `../App/u8g2` / `../u8g2`；新增或升级 u8g2 文件时三处同步。Keil 的 C 编译器 MiscControls 已加 `--split_sections`（EIDE 对应 `one-elf-section-per-function`），未选中的后端/未引用的 u8g2 函数由链接器丢弃；如果 LCM 版体积异常变大，先查这个选项是否被工程文件覆盖。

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

`main()` 的顺序同样是依赖顺序：喂狗钩子 → 复位原因 → `bsp_gpio_init()` → `bsp_key_init()` → `sensor_init(&sensor_cs1237_ops)` → `param_init()` →（可选，`DPS_USING_CAL_SELFTEST=1` 时）`sensor_cal_selftest()`、`app_cal_selftest()` → `app_alarm_init()`（按 P18 建立继电器初始状态）→ `app_menu_init()` → `app_log_init()` → 测量线程。

时钟细节：AHB 与 APB 均不分频，因此 PCLK = 48 MHz。**LPUART1 是例外**——它的内核时钟是 RCH 经预分频（常用 /2 ≈ 24 MHz），而 UART1/UART2 直接使用 PCLK。两者的波特率配置不能互相照抄。

### 无堆、静态线程模型

`RT_USING_HEAP` **关闭**，`rt_thread_create()` 与 `rt_malloc()` 都不可用。线程必须用 `rt_thread_init()` 配静态 TCB 和静态栈数组创建；`main.c` 文件尾有可直接复制的模板。

现有线程（优先级数字越小越高）：

| 线程 | 优先级 | 栈 | 周期 | 职责 |
|---|---|---|---|---|
| main | 10 | 384 B | — | 初始化 + 保活 |
| 菜单 `menu` | 15 | 384 B（FIT=0）/ 768 B（FIT=1，当前） | 10 ms | 扫描按键、编辑/保存参数、P96/P97/P99 标定的按键前端（菜单未接 LCD，日志反馈） |
| 测量 `measure` | 20 | 512 B | 100 ms | 读 CS1237、滤波/换算、报警判定 |
| 日志 `log` | 25 | 512 B | 1 s | 周期状态行到 RTT；仅 `DPS_USING_LOG && DPS_USING_RTT` 时存在 |
| idle | 最低 | 192 B | — | 喂狗钩子 |

预算：每个 TCB 实测 120 B，每个线程栈 256–512 B 起步（一次 `rt_kprintf` 约占用 90–150 B 栈深）。`RT_MAIN_THREAD_STACK_SIZE` 已因初始化调用链从 256 提到 384（自检构建 896），不要随意调回。栈大小的核对方法见“构建与烧录”的线程栈表：callgraph 最深调用链 + 64 B 必须小于配置的栈。

**一次采样的数据流（每 100 ms）**

```
CS1237 DOUT↓（EXTI 释放信号量）→ cs1237.c 读 24 位 → sensor_cs1237.c 滑窗滤波
  → sensor.c 曲面模型/三点换算 − P98 零点
  → app_measure.c P17 一阶低通 + P9 压力/重量
  → app_alarm.c E.1～E.5 → 继电器 + 指示灯
  → app_log.c 每秒快照到 RTT（日志线程，不访问总线）

配置流（菜单线程，10 ms 扫描）：bsp_key.c → app_menu.c 状态机 → param_save() → Flash A/B 槽
标定流（按键前端）：app_menu.c P96 → app_cal.c 接口层 → sensor_cal.c 拟合 → param_save()（以后的 485 前端直接调 app_cal_*）
显示流（当前仅初始化/自检）：display_* 服务层 → display_lcm59020.c（HT1620）或 display_st7567.c（ST7567 + u8g2）
```

所有等待必须使用阻塞接口（`rt_thread_mdelay`、`rt_sem_take` 等）。任何线程如果裸自旋等标志、始终不让出 CPU，就会饿死 idle。

### 延时：不要用 `std_delayus()` / `std_delayms()`

厂商的 `std_delayus()`/`std_delayms()` 直接改写 SysTick 装载值，会破坏 RT-Thread 的 1 ms 节拍（调度与喂狗都受影响）。`board.c` 用 `rt_hw_us_delay()` 覆盖了内核的 `RT_WEAK` 空实现（NOP 忙等，按 48 MHz 粗标定），位操作类驱动（如 CS1237）只用它；毫秒级等待一律 `rt_thread_mdelay()`。

### 看门狗与故障恢复

- **IWDG** 在 `rt_hw_board_init()` 中最先启动，之后无法停止，只能靠复位。由 `main()` 注册的空闲线程钩子（`rt_thread_idle_sethook`）喂狗。idle 一旦被饿死（任何线程永久阻塞），芯片约 4.1 s 后复位。调试 halt 是安全的：`iwdg_init()` 使能了 DBG 冻结。
- **HardFault**：`App/Source/interrupts.c` 强定义覆盖了 `rt_hw_hard_fault_exception()`（libcpu 中是弱定义）。它用裸 RTT 输出压栈现场，不依赖内核或 `rt_kprintf`；通过 PSP 与 MSP 的区分（`context_rvds.S` 按 `EXC_RETURN` bit2 选择）判断线程还是中断上下文，打印后死循环等 IWDG 复位。Cortex-M0+ 没有 CFSR/HFSR，只能给出压栈寄存器现场。
- **复位原因**：`main()` 快照并清除 `RCC->CSR2` 的复位标志（bit0=PVD、bit1=LOCKUP、bit3=NRST、bit4=POR、bit5=SW、bit6=IWDG）并打印。必须直接读寄存器原值：`std_rcc_get_reset_flag()` 返回 bool，拿不到完整信息。

## 参数持久化（`param.c` / `param.h`）

P1～P18 存放在 Flash 最后两页，应用 IROM 已收缩到 `0xFC00`：

```
0x08000000 ~ 0x0800FBFF   应用代码（uvprojx 与 eide.yml 的 IROM 均为 0xFC00）
0x0800FC00 ~ 0x0800FDFF   参数槽 A（512 B 页）
0x0800FE00 ~ 0x0800FFFF   参数槽 B（512 B 页）
```

- 每次保存写**非活动槽**，记录 = 16 B 头（magic/version/size/sequence/crc）+ 156 B 数据 = 172 B；序号递增 + CRC32（覆盖整条记录，计算时 crc 字段按 0）。写后回读比对，成功才切换活动槽；擦写中掉电则上电回退到旧槽，两槽都坏才回落默认值。当前 `PARAM_VERSION` = 4。
- **版本迁移**：加载时识别旧布局并按旧长度分段校验 CRC，字段原样搬入新结构，`param_init()` 随后自动 `param_save()` 改写成当前版本；迁移写失败只影响落盘，本次运行的 RAM 参数仍然有效，下次上电重试。新增布局版本时按同样方式保留旧版读取路径，否则升级会丢参数。现有旧布局：
  - **v1**（version=1、size=68、整条 84 B）：只有 P1～P18，标定与零点字段清零，设备回到未标定状态；
  - **v2**（version=2、size=92、整条 108 B）：含三点标定，仅新增的 `zero_offset` 清零，标定数据保留；
  - **v3**（version=3、size=96、整条 112 B）：含三点标定与 `zero_offset`，v4 新增的曲面模型字段清零，随后自动改写成 v4。
- 写前解锁目标页所在的 WRP 位（`FLASH_SINGLE_WRP_SIZE` = 8 KB 一位，1 = 不保护），写完恢复原 WRP 并重新上锁；不要改成无条件清 WRP。
- P8 是“保存全部参数”命令，**不是持久化字段**，`dps_param_t` 里没有它。
- 结构体中的 `cal_raw[3]` / `cal_pressure[3]` 是三点标定数据（压力单位 0.01 MPa），由 P99 菜单写入；有效性由 `sensor_calibration_valid()` 按“压力递增 + 原始值单调 + 跨度足够”推导，不存标志位，默认全 0 即无效。
- `zero_offset` 是 P98 写入的零点（DIFF，单位 0.01 MPa），`sensor_read()` 在三点换算后整体减去；P99 标定完成时自动清零。P98 是动作命令，**不改变结构体编号**，只写这个字段。
- v4 追加的 `cal_model_m/n`、`cal_p_center/half`、`cal_t_center/half`、`cal_c[3][3]` 是多点/温度补偿曲面模型：`cal_model_m=0` 时模型无效，换算走三点分段线性；有效时由 P97 菜单、P96 温度补偿标定（`app_cal_commit()`）、上电三点迁移或 `sensor_cal_fit_single()`/`sensor_cal_fit_three_point()`/`sensor_cal_fit_auto()` 写入，`sensor.c` 读取时关中断快照 15 个字段。P99 只写三点数据，P97/P96 只写模型（两者共用同一组字段，后做的覆盖先做的）；三点数据与模型独立存放，互不清除。
- 字段顺序/类型变化会改变掉电存储格式，必须同时递增 `param.c` 的 `PARAM_VERSION`；记录大小必须保持 4 字节整数倍（有编译期断言）。
- `param_save()` 同步阻塞约 3–5 ms，不可在中断中调用，当前为单写者（菜单线程；P96 的落盘经 `app_cal_commit()`，也在菜单线程里）。以后出现第二个写参数的线程（如 485 线程）时要加互斥量。
- 默认值在 `param.c` 的 `s_defaults`（说明书明确的 P3/P4=2、P18=0，其余未给出项为 0 并标注待确认）；**修改参数范围/步长只改 `app_menu.c` 的 `s_menu_items[]`，改默认值只改 `s_defaults`**。
- 改 IROM 大小必须在 `uvprojx` 的 `IROM`/`OCR_RVCT4` 与 `eide.yml` 的 `mem.size` 两处同步；如果恢复成 `0x10000`，链接出的代码可能覆盖参数页。

## 板级 I/O（`dps_board.h` 是引脚的唯一来源）

所有引脚宏集中在 `App/Include/dps_board.h`，与原理图网络名一一对应；驱动层只引用这里的宏，改硬件先改该文件。有效电平也是由原理图推导的，写驱动时不要按“高电平有效”的直觉改：

- 继电器 JQ1（PA2）：高电平吸合
- 光耦输入 IO_INPUT1/2（PA0/PA1）：导通时引脚为低
- 按键 KEY2–KEY4（PA4–PA6，3 键）：按下为低，外部 10k 上拉，内部不再开上拉；原 KEY1（PA3）已取消，PA3 改作 PT100 温度输入（ADC_IN3）
- 指示灯 LED2–LED4（PA7/PA8/PB0）：低电平点亮

原四位数码管的段线/位选定义已随显示驱动移除。PB3~PB5 已分配给第一版显示的 HT1620（见下节）；PB6~PB8、PA15、PB1 分配给第二版 ST7567（PB8=SPI2_SCK、PB7=SPI2_MOSI、PB6=CSB、PA15=A0、PB1=RST，均为占位，待原理图确认）；PA9~PA12 预留给 LPUART1/UART1/I2C1。

输出初始化约定：先写 ODR 再切输出模式，保证上电瞬间继电器不误吸合、灯不闪；初始化后继电器释放、指示灯全灭。

## 按键 / 菜单

- `bsp_key.c`：`bsp_key_scan()` 由调用方周期驱动（菜单线程 10 ms），连续 3 次采样一致才认账（约 30 ms）。提供稳定电平 `bsp_key_is_down()` 和读后清除的按下事件 `bsp_key_pressed_event()`。
- `app_menu.c`：密码页 + 参数设置页 + 标定页状态机（**3 键：SET/UP/DOWN**）；**菜单尚未接 LCD**，菜单状态与操作结果通过 RTT 日志（前缀 `menu:`）反馈。正常态短按 SET → 密码页 `P01…P99`（连续编号，UP/DOWN 逐个选择；有定义的编号为 P1～P18、P8、P98，以及 P99（FIT=0 三点标定）或 P96、P97（FIT=1：温度补偿标定、拟合标定）；其余编号可选中但 SET 不执行动作）；密码页短按 SET 进入参数页或执行动作项，长按 SET 或 30 s 超时返回正常态。参数页 UP/DOWN **直接调整整个值**（短按 ±1，按住 500 ms 后每 100 ms 连发，2 s/4 s/6 s 后步进升为 10/100/1000，到 min/max 夹紧），短按 SET 写回参数并**立即 `param_save()`**，**成功后直接回密码页**，失败记录 `E-n` 并停留约 800 ms 后回密码页；长按 SET 或 30 s 超时返回正常态。正常态有锁存报警且 P7=0 时，短按 SET 先执行手动恢复、不进菜单；P7=1 时始终进菜单。
- **P98 零点清零**：密码页选 P98 后短按 SET，采集当前压力存为 `zero_offset` 并**自动 `param_save()`**；未标定 `E-4`、采样超时 `E-3`、保存失败 `E-1`/`E-2`，结果记录后回密码页。零点不改变三点标定数据，只做整体平移。
- **P99 三点标定（仅 `DPS_USING_SENSOR_FIT=0`）**（对照量产参考工程的操作习惯）：密码页选 `P99` 后短按 SET 进入；每点直接编辑该点压力（0.01 MPa，两位小数）。**UP/DOWN 调压力**（短按 ±0.01 MPa，按住 500 ms 后连发，2 s/4 s/6 s 后步进升为 0.10/1.00/10.00 MPa，到边界夹紧），**短按 SET 取 `sensor_get_last_raw()` 并进入下一点**。第 3 点 SET 后统一校验压力递增 + 原始值单调（允许反相）+ 相邻跨度 ≥ 1000，通过才整体写回参数、清零 `zero_offset` 并**自动 `param_save()`**，**成功后直接回密码页**；失败 `E-4` 不写 RAM/Flash；采样失败打印 `menu: cal point X sample failed` 并停留在当前点，恢复后可重试。标定用局部缓冲，长按 SET 取消并回正常运行态，原标定不变；**标定页不参与 30 s 超时**。
- **P97 拟合标定（仅 `DPS_USING_SENSOR_FIT=1`，单温度 N=1）**：密码页选 `P97` 后短按 SET 进入；UP/DOWN 选压力点数 M（3~8），短按 SET 开始第 1 点；每点 UP/DOWN 调压力（加速规则同上）。**短按 SET 后经 `app_cal_acquire_wait()` 等待 SET 之后的新样本，最近 5 个新样本极差 ≤ 5000 计数（约 0.5 s）才记录并进入下一点；3 s 未稳定打印 `menu: fit point N sample timeout` 并停留当前点**；最后一点后调用 `sensor_cal_fit_single()`（n=1；≥3 点时先拟合 m=3，不通过再退回 m=2），通过才写曲面模型、清零 `zero_offset` 并 `param_save()`，成功直接回密码页；拟合失败 `E-4`，旧模型不变；长按 SET 取消；**标定页不参与 30 s 超时**。P97 与 P99 编译期互斥，数据独立存放。P97 不经过 `app_cal` 会话；已有温度补偿模型（n>1）时照常执行，**直接覆盖为单温度模型**，不提示、不拦截。
- **P96 温度补偿标定（仅 `DPS_USING_SENSOR_FIT=1`，M 个压力点 × N 个温度点）**：`app_menu.c` 只是按键前端，网格、校验、稳定判定、拟合、落盘全在 `app_cal` 接口层。密码页选 `P96` 后短按 SET 进入（PT100 无效时不进入，`E-3`）；UP/DOWN 选压力点数 M（3~8，默认 5），SET；UP/DOWN 选温度点数 N（2~7，默认 3），SET 开启会话。**每个温度点**：恒温后短按 SET，非阻塞等待 PT100 温度稳定（10 个新样本极差 ≤ 1.0 ℃，最长 30 min），自动记录温度后进入本行第 1 个压力点。**每个压力点**：第 1 个温度点用 UP/DOWN 输入压力（加速规则同上），后面各行压力固定、UP/DOWN 不起作用；短按 SET 后非阻塞等待原始码稳定并录入（口径同 P97）。全部录满后 `app_cal_fit()` 拟合（`sensor_cal_fit_auto()`，高阶优先），打印阶数、最大回代误差和全部网格点（每点一行 `cal: p,t,u`），再 `app_cal_commit()` 写模型、清零 `zero_offset` 并 `param_save()`，成功回密码页。**逐点校验失败（温度次序或间距、压力递增、原始码方向或跨度）和等待超时只打 `menu: tcal ...` 日志并停留原处，按 SET 可重试，不进入 E-n 提示态**（提示态会退回密码页，丢掉已采好的温度行）；拟合失败释放会话并返回 `E-4`；长按 SET 取消（`app_cal_abort()`）并回正常运行态；**标定页不参与 30 s 超时**。温度可以升温或降温采集。
- **上电自动迁移（FIT=1）**：菜单线程启动时若曲面模型无效且三点数据有效，调用 `sensor_cal_fit_three_point()` 用 `cal_raw[]/cal_pressure[]` 生成模型并 `param_save()`：只接受**经过三点的单调二次曲线**；若二次在标定区间内非单调（三点数据曲率/一致性差），**不迁移**，继续用三点分段线性（不退化为直线：直线不经过被舍弃的点，该点读数会偏移）。迁移**保留 P98 零点**，不修改三点数据；P97 手动标定可覆盖。日志：`menu: 3pt->fit m=... err=... saved` 或 `menu: 3pt quadratic not monotonic, keep 3pt`。
- **参数页短按 SET 立即 `param_save()` 写 Flash**；P8 保留为“保存全部”的快捷命令。参数页不再按位编辑：UP/DOWN 每次调整整个值，短按 ±1，按住 500 ms 后每 100 ms 连发，2 s/4 s/6 s 后步进升为 10/100/1000，到 min/max 夹紧；2 位小数参数按 0.01 存储，初始步进 1 即 0.01。短按 SET 在正常态进密码页（报警优先）、在密码页进入参数/执行动作、在参数页保存并回密码页、在标定页确认当前点；长按 SET 在密码页/参数页/标定页返回或取消。
- 菜单当前未接 LCD：菜单状态（选中编号、当前值、标定进度）与操作结果只能通过 RTT 日志（前缀 `menu:`）观察。正常态短按 SET 在报警锁存且 P7=0 时触发 `app_alarm_confirm()` 手动恢复；报警状态由 `app_alarm.c` 的指示灯与继电器体现。
- P5/P6/P16 以 2 位小数编辑（存储单位 0.01），P1/P2/P3/P4/P7/P9～P15/P17/P18 为整数；范围与显示小数位集中在 `s_menu_items[]`。`decimals` 字段尚未被菜单/显示层使用，保留给后续显示实现。
- 按键业务映射集中在 `app_menu.h` 的 `APP_MENU_KEY_*` 三个宏，原理图未标注业务名称，实物核对后只改宏。

## 显示层（`display.c` / `display_ops_t`）

显示按“服务层 + 可替换后端”分层，**应用/菜单只包含 `display.h`**，不直接调用某个屏的驱动：

| 文件 | 职责 |
|---|---|
| `display.c/h` | 统一 API、后端 ops 表、数字/文本格式化 |
| `display_lcm59020.c/h` | 第一版后端：LCM59020 面板段表/字符/语义图标 |
| `ht1620.c/h` | HT1620 控制器：CS/WR/DATA 位操作、显示 RAM 写入 |
| `display_st7567.c/h` | 第二版后端：ZKYD-COG12864B-035 128×64 / ST7567 4-SPI + 硬件 SPI2，内部使用 u8g2 |
| `App/u8g2/` | u8g2 最小子集（BSD-2-Clause）：核心绘图/字体/ST7567 驱动；只保留 `u8g2_font_5x7_tf`，不编 `u8g2_fonts.c`/`u8g2_d_setup.c`/`u8g2_d_memory.c` |

- **选择**：`rtconfig.h` 的 `DPS_DISPLAY_LCM59020` / `DPS_DISPLAY_ST7567` 必须且只能一个为 1（`display.h` 有 `#error` 检查），`DISPLAY_DEFAULT_OPS` 随之指向对应的 ops 表；`DPS_DISPLAY_SELFTEST=1` 时 `main()` 调用通用 `display_test_pattern()`。两个宏用 `#ifndef` 包裹，允许 EIDE Target 用 `-D` 覆盖。EIDE 工程有两个 Target：`2088`（LCM59020，`-DDPS_DISPLAY_LCM59020=1 -DDPS_DISPLAY_ST7567=0`）和 `2088_ST7567`（反向），通过 EIDE 状态栏/项目视图的 `Switch Target` 按钮或 VS Code 任务 `显示固件: 切换 LCM59020 / ST7567` 切换；两个后端实现文件整体用 `#if` 包裹，未选中的后端不产生符号；u8g2 源文件仍登记在两套构建里，LCM 版靠 `--split_sections` + 链接器丢弃（实测 +68 B）。
- **ops 表**：`display_ops_t` 含 `init/clear/flush/show_char/set_decimal_point/set_unit/set_icon/set_scale/set_backlight` 和 `digit_count`；未实现的函数指针可为 `RT_NULL`，`display.c` 安全跳过。`display_init()` 失败时只记录日志，后续绘制为空操作，不会崩。
- **通用 API**：`display_show_char/text/uint()`、`display_set_unit()`、`display_set_icon()`、`display_set_scale(0~1000)`、`display_set_decimal_point()`、`display_clear/flush()`。逻辑字符位固定 8（`DISPLAY_MAX_DIGITS`），图形屏后端把这 8 位映射到自己的版面。显示层不做互斥，约定单线程写者（菜单/界面线程）。
- **第一版 LCM59020**：1/4 Duty、1/3 Bias，HT1620 三线（CS/WR/DATA，只写），RAM 32×4，地址=SEG、bit0~3=COM1~COM4；引脚是 `dps_board.h` 的 `DPS_HT1620_*`（当前 PB3=CS/PB4=WR/PB5=DATA，工程假设，需原理图核对；已避开 PA9~PA12 串口/I2C 和 PA13/PA14 SWD）。
- **段码表**：`display_lcm59020.c` 的 `s_digit_map`（D1~D8×A~G）和 `s_symbol_map`（X1~X21、S1~S34）按 `../DOC/LCM59020_段码排布说明.md` 第 6 节逐格整理；小号 D6~D8 的 A~D 在 COM 上与大号相反。单位/图标通过 `LCM59020_SYM_*` 别名映射，D1~D4 的点位是 S15~S18；改表后跑 `python -I tools/lcd_map_check.py`（当前 111 个单元全部一致）。
- **资料冲突**：模组说明写 CS 高有效、RC 256K，与 HT1620 手册（CS 低有效、32.768k 晶振）矛盾。按芯片手册实现；若实物 CS 带反相器，把 `ht1620.c` 的 `HT1620_CS_ACTIVE_HIGH` 改为 1。不发送时钟源命令；COM 行序按 COM1~4↔COM0~3 顺序。
- **电平**：模组 VDD=3.0 V、MCU 3.3 V，HT1620 输入绝对上限 VDD+0.3 V，已到边界，上板实测确认。
- **第二版 ST7567**：`display_st7567.c` 已实现，内部用 u8g2 `_1` 页缓冲模式（`u8g2_t` + 128 B tile buffer，不做 1 KB 全屏显存）。硬件 128×64、1/65 Duty、1/9 Bias、4-SPI；SPI2 主机 3 MHz（48 MHz / 16）、模式 0、MSB first。引脚占位：PB8=SPI2_SCK(AF0)、PB7=SPI2_MOSI(AF0)、PB6=CSB、PA15=A0、PB1=RST（见 `dps_board.h`，待第二版原理图确认）。u8g2 变体默认 `u8x8_d_st7567_enh_dg128064`（x_offset=0）；若整体偏 4 列改 `..._enh_dg128064i`；方向用 `DPS_ST7567_U8G2_ROTATION`（默认 `U8G2_R0`）。当前 `flush()` 只画边框、8 字符、小数点、单位和 0~1000 刻度条，状态图标（`display_icon_t`）只保存状态、图形版面后续再接；可用 `display_st7567_get_u8g2()` 拿句柄画自定义界面。
- **ST7567 资料冲突**：模组说明写 CSB 高有效、VDD +5.0 V；ST7567 手册/u8g2 为 CSB 低有效、VDD 绝对最大 4.0 V。驱动按芯片手册、3.3 V 供电；若实物 CSB 带反相器把 `display_st7567.c` 的 `DPS_ST7567_CS_ACTIVE_HIGH` 改 1。模组说明的指令表是图片，驱动以 u8g2 `u8x8_d_st7567.c` 和 ST7567 手册为准。
- **未接**：菜单尚未接入显示层（仍走 RTT 日志）；ST7567 的状态图标图形版面尚未实现（先保存状态）；背光（LCM59020 模组 LEDK/LEDA、ST7567 的 LED-K）当前都没有 MCU 引脚，`set_backlight` 为空实现。

## 测量处理与检测/报警（`app_measure.c` / `app_alarm.c`）

测量线程的处理链：`sensor_read()` → `app_measure_update()` → `app_alarm_update()`。两个模块都**不建线程**、不访问总线；报警状态机只由测量线程推进，菜单线程仅投递手动恢复请求。

- `app_measure.c`：P17 一阶低通（Q16 定点，`tau = P17 × 20 ms`，`Ts = APP_MEASURE_PERIOD_MS = 100 ms`，P17=0 直通）、P9 选择压力/重量、P1/P2 灵敏度换算。重量公式 `m_kg = P × D² × n / 1249`、`W_kg = m_kg × P12/1000 − P13`，显示 `W_kg/10`（0.01 t）；1249 由 π/4 ÷ 9.80665 推得，误差 < 0.5%。
- 存储单位：P5/P6 为 0.01 个工程单位（0.01 MPa 或 0.01 t），P16 恒为 0.01 MPa，P12 为千分比倍率（1000=1.0），P13 为 kg。**阈值参数为 0 表示该功能关闭**——默认值全 0，否则一上电就报警。
- `app_alarm.c`：E.1/E.2 在检测输入由断到通的瞬间取基准，偏差超过 P1/P2 换算出的阈值并持续 P3/P4 秒触发；E.3/E.5 始终检测，E.4 仅在任一检测输入有效时检测（避免待机低压误报）。E.3/E.4 比较当前工程量，E.5 恒比较压力。E.3/E.4/E.5 固定确认 300 ms、回差为阈值 1/16。
- 恢复：P7=1 条件消失即清除；P7=0 保持锁存，正常运行态短按 SET 键清除（`app_alarm_confirm()` 只投递请求，实际清除在测量线程）。触发即撤防，必须等条件先消失才重新武装，避免原因未消失时反复报警。
- 输出：任一报警 → 继电器动作（P18=0 常闭：正常吸合、报警释放；P18=1 常开：正常释放、报警吸合），复位后线圈默认释放。指示灯 `APP_ALARM_LED_RUN/DETECT/OVERLOAD` 对应 LED2/LED3/LED4，映射集中在 `app_alarm.h`，待面板核对。
- 报警代码优先级 E.1 > E.2 > E.5 > E.3 > E.4（`app_alarm_display_code()` 供日志使用）；菜单打开期间不处理手动恢复。
- 采样无效（超时/未标定）时不建基准、不判定新报警、不自动清除已锁存报警。P9 切换会改变检测所用单位，`app_alarm_update()` 检测到模式变化即作废旧基准。
- 这些算法口径是工程约定（说明书 Q-01～Q-14 未定义）：改判定时序/优先级只动 `app_alarm.c`，改换算只动 `app_measure.c`。

## 传感器抽象层（`sensor.c` / `sensor_cs1237.c`）

- `sensor_ops_t` 把具体 ADC 与业务隔开；`sensor_init(&sensor_cs1237_ops)` 绑定后端并初始化芯片，`sensor_read()` 返回原始值/压力（0.01 MPa）/`calibrated`/`saturated`。
- **单读者约定**：只有测量线程访问 CS1237 总线。P99/P97/P96 标定只读 `sensor_get_last_raw()` 维护的最近原始值快照（1 s 内有效），不要从菜单线程或其它线程直接调用 `cs1237_*`，否则会与测量线程争用 SCLK/DOUT。
- 三点换算为分段线性，使用 `int64_t` 中间量（原始差 × 压力差会超 32 位），除法带符号四舍五入；**范围外不再夹紧**，按最近一段斜率外推（与量产参考工程 `CalPressur()` 一致），`saturated` 仅表示原始值超出三点标定跨度，供日志观察。原始值允许随压力上升或下降，标定校验按实际方向判断单调性。
- 换算结果再减去 `param->zero_offset`（P98 零点）后返回；`sensor_raw_to_pressure()` 本身不减零点，P98 采集用的就是未平移的值。
- 标定数据存在 `dps_param_t` 末尾，sensor 层不拥有存储；菜单是唯一写者，sensor 读取时关中断快照 6 个字段。
- `DPS_USING_SENSOR_FIT=1` 时先查曲面模型：模型有效就用 `sensor_cal_eval()` 反解压力（n=1 不使用温度）。**n>1 且温度失效时不回退三点**——只做过 P96 的设备没有三点数据，回退会让读数变成 `----`、不再判定新报警；改用 `t_center` 代入（t̂=0），读数失去温补但保持有效，`saturated` 置位标出降级。模型无效或反解失败才回退三点分段线性。`sensor_calibration_valid()` 即“模型有效或三点数据有效”，不再要求温度有效。
- 温度接口：`sensor_set_temperature(t_01c, valid)` / `sensor_get_temperature()`，单位 0.1 ℃；超过 `SENSOR_TEMP_STALE_MS`（5 s）未更新视为无效。温度源为 `sensor_temp.c` 的 PT100 采集（见下节），测量线程每秒更新一次；PT100 未接或读数无效时接口返回 false。`sensor_get_temperature_with_tick()` 额外返回更新节拍，供 `app_cal` 判别新样本。

## 温度采集 PT100（`sensor_temp.c` / `sensor_temp.h`）

- **硬件**：PT100 接 GND，1 kΩ 上偏置电阻从 VREF(VDDA) 接到 PA3，ADC_IN3 采样。引脚/通道/偏置电阻/接法全部在 `dps_board.h` 的“温度采集 PT100”一节；默认 `DPS_TEMP_PT100_TO_GND=1`，若 PT100 接 VREF、电阻接 GND 则改 0。PA3 在 LQFP32 上确认是 ADC_IN3（数据手册表 3-1），原 KEY1 已取消。
- **换算**：ADC 8 点排序去掉 2 大 2 小取中间 4 点均值 → 比值法 `R_pt = R_ref × code / (4095 − code)`（消去 VREF 绝对误差）→ 查 IEC 60751 阻值表（−50~200 °C、1 °C 步进、0.01 Ω）并线性插值 → 0.1 °C 一阶 IIR（旧 3/4 + 新 1/4）。
- **更新**：测量线程每 100 ms 调 `sensor_temp_update()`，内部按 `SENSOR_TEMP_PERIOD_MS`（1 s）限速；有效时调用 `sensor_set_temperature()`，无效（ADC 超时/开路/短路/超范围）时立即置无效并重置滤波。
- **ADC**：轮询、单通道、软件触发、16 MHz（48/3）、119 周期采样；校准按厂商 `ADC_Poll` 示例先在 3 周期配置下 enable→calibrate→disable，再切正常配置。等待 EOC 有循环上限，不使用中断/DMA，也不使用 `std_delayus()`。
- **精度与自热**：R_ref=1 kΩ 时约 0.8 °C/LSB、PT100 自热约 0.9 mW（0 °C），接近薄膜 PT100 的 1 mW 上限；需要更低自热可把 R_ref 改 1.5~2.2 kΩ（分辨率劣化到 1.2~2 °C/LSB）。分压上端必须与 ADC 参考同源。绝对精度受 12 位 ADC 偏移/增益限制（偏移最大 4 LSB，约 3 °C），简单分压方案通常为 ±2~3 °C，用于压力温度补偿足够，高精度测温需外部运放/ADC。
- **日志**：`app_log.c` 的周期行末尾增加 `T=<温度>`（0.1 °C，如 `T=25.3`、`T=-5.0`），无效时 `T=--`；`RT_CONSOLEBUF_SIZE` 相应从 64 提到 96，日志线程栈从 384 提到 512 B（Keil callgraph 最深 356 B）。
- **资料**：`../../MiGan/DOC/CIU32F032x6x8数据手册_V1.5.md`（仓库外的兄弟工程，引脚表 3-1、ADC 特性 4.5.14）——本工程 `DOC/` 下未随附该数据手册。

## 标定接口层（`app_cal.c` / `app_cal.h`）

把“什么数据算合格、怎么拟合、怎么落盘”集中在这一层，前端只负责取数和交互。**新增标定入口（按键、485、其它通信）时接这一层，不要把校验和拟合逻辑写进前端。**

- **分工**：按键菜单 `app_menu.c`（P96）是第一个前端；以后的 485 上位机标定是第二个前端，调用同一组 `app_cal_*()`。本模块不建线程、不处理按键、不打印日志，前端根据返回码自己决定怎么提示。调用示例见 `app_cal.h` 文件头。
- **会话**：`app_cal_begin(owner, m, n)` 开启，同一时间只有一个前端能标定（`APP_CAL_ERR_BUSY`）；会话由 `owner`（`APP_CAL_OWNER_MENU` / `APP_CAL_OWNER_HOST`，新前端加自己的枚举值）独占，其它前端调用录入/收尾函数返回 `APP_CAL_ERR_STATE`。结束只有两条路径：`app_cal_commit()` 或 `app_cal_abort()`。**没有提交就离开的前端必须 `abort`**，否则会话一直占着，下一次 `begin` 只会返回 `ERR_BUSY`。
- **录入**（前端给数据）：`app_cal_set_pressure()`、`app_cal_set_temperature()`、`app_cal_capture(owner, pi, ti, raw)`。校验不通过时不录入、返回 `APP_CAL_ERR_DATA`，原因用 `app_cal_last_fail()` 读（`app_cal_fail_t`）。规则：
  - 温度点按下标递增录入，不能跳过或改写；与上一点间距 ≥ 5.0 ℃；第 3 点起差值方向与第 1、2 点相同（升温、降温采集都可）。
  - 已录入的相邻压力点严格递增，且都已设定压力值。
  - 所有温度行内相邻的已录入原始码方向一致（升、降都可，由第一对录入的点决定），跨度 ≥ `SENSOR_CAL_MIN_SPAN`。
- **设备自采**（非阻塞步进，前端在自己的周期循环里推进）：`app_cal_temp_capture_start/poll(owner, ti)` 等 PT100 稳定后录入温度；`app_cal_point_capture_start/poll(owner, pi, ti)` 等原始码稳定后录入压力点（采样前先查压力是否递增）；`app_cal_acquire_start/poll()` 只取一个稳定值、不入网格，`app_cal_acquire_wait()` 是它的阻塞封装（P97 的取样用它）。稳定口径：原始码 5 个新样本极差 ≤ 5000 计数、超时 3 s；温度 10 个新样本极差 ≤ 1.0 ℃、超时 30 min。“新样本”只认采集开始之后更新的样本。采集步进是单实例，再启动返回 `APP_CAL_ERR_BUSY`。
- **收尾**：`app_cal_fit()` 只拟合不改参数（先整理温度行顺序，再 `sensor_cal_fit_auto()`），前端可以先看结果；`app_cal_commit(owner, &model)` 写模型、清零 P98 零点、`param_save()` 并结束会话（落盘失败也结束：RAM 中已是新模型，与 P97 一致）。
- **并发约定**：除 `app_cal_acquire_wait()` 外都不阻塞，可在任意线程调用；`app_cal_fit()`（25~100 ms）和 `app_cal_commit()`（Flash 写 3~5 ms）必须在线程上下文。`param_save()` 目前是菜单线程单写者，出现第二个写参数的线程后要给 `app_cal_commit()` 加互斥量（标定落盘只走这一个入口）。P97 不经过会话，两个前端同时标定只靠采集步进的 `ERR_BUSY` 兜底——接 485 时建议把 P97 也迁到会话上（N=1）。
- **资源**：静态会话体约 390 B（`sensor_cal_grid_t` 296 B + 稳定窗口 40 B）。`DPS_USING_SENSOR_FIT=0` 时整个模块编译为空。
- **自检**：`DPS_USING_CAL_SELFTEST=1` 时 `app_cal_selftest()` 按上位机前端的用法走一遍接口（显式给温度和原始码：会话锁与所有者、温度间距/次序、未录满不能拟合、原始码方向/跨度、压力递增、降序温度行整理、拟合反解、放弃），不提交、不写 Flash，输出 `cal api: PASS/FAIL`。

## 多点/温度补偿标定（`sensor_cal.c`）

- **位置**：整套算法在 `App/Source/sensor_cal.c` + `App/Include/sensor_cal.h`，不依赖 RT-Thread、不访问总线、不读写 Flash；`sensor.c` 只做编译期选择、参数快照和 P98 零点。
- **开关**：`rtconfig.h` 的 `DPS_USING_SENSOR_FIT`，0=三点分段线性（P99 三点菜单，`sensor_cal.c` 编译为空）；1=曲面模型 + P97 单温度多点拟合菜单 + P96 温度补偿标定（P99 隐藏），**当前 rtconfig.h 配置为 1**。`DPS_USING_CAL_SELFTEST=1` 时启动跑合成数据自检（`sensor_cal_selftest()` 和 `app_cal_selftest()`），要求同时 `DPS_USING_LOG=0`（6 KB SRAM 放不下日志线程、自检网格和自检用的 896 B main 栈）。
- **模型**：`u = ΣΣ c[a][b]·p̂^a·t̂^b`，p、t 归一化到 [-1,1]；m=2~3、n=1~3。第一阶段逐温度拟合 u(p)，第二阶段逐系数拟合 k_a(t)；运行期只做 `k_a(t)` + 牛顿反解，不再拟合。
- **校验**：点数/网格/单调坐标/正规方程主元/`du/dp` 同号/回代误差 ≤ 0.5% 量程（`SENSOR_CAL_MAX_ERROR_PERMILLE`），任一失败不覆盖旧模型。
- **耗时实测**（48 MHz 软浮点，5×4 网格）：单次 3×3 拟合含校验约 3～5 ms；`sensor_cal_fit_auto()` 四组阶次约 37～38 ms；`sensor_cal_fit_single()`（P97 用）同量级。8×7 网格按样本数推算约 10 ms / 100 ms。运行期反解约 30～80 µs。自检构建打印 `cal bench: fit33 x5=... ms, auto=... ms` 和 `cal single: ...`。
- **标定入口**：FIT=1 时有两个。P97 菜单做单温度多点标定（`sensor_cal_fit_single()` → `sensor_cal_model_store()` → `param_save()`，不经过 `app_cal`）；M×N 温度补偿标定走 `app_cal` 接口层（见上一节），目前的按键前端是 P96 菜单，以后的 485 前端调用同一组接口。FIT=1 时 P99 隐藏；P96 与 P97 共用模型字段，后做的覆盖先做的。
- **P97 阶次选择**：`sensor_cal_fit_single()` 从高到低试，≥3 点时先拟合 m=3，通过校验即采用，不通过再退回 m=2（只有 2 点时只能取直线）。不取“第一个达标的低阶”：LS 直线把抛物线残差平分（两端 +NL/2、中点 −NL/2），非线性 ≤ 约 1% 量程时直线也能通过 0.5% 校验，中段会留下最大 0.5% 量程的残差。`sensor_cal_fit_auto()`（M×N，由 `app_cal_fit()` 调用）同样高阶优先：按 (3,3)→(3,2)→(2,3)→(2,2) 尝试（受点数约束；有 2 个以上温度点时不考虑 n=1），取第一个达标模型；全部候选都没过单调性检查时最大误差输出 -1。`tools/cal_surface_ref.py` 的 `fit_auto()` 顺序与固件一致。
- **网格**：`sensor_cal_grid_reset()` 的压力/温度数组可为 NULL（先建空网格，随后逐点写入，`app_cal` 用这种方式）；`sensor_cal_grid_sort_temperature()` 在温度点按降温次序采集时翻转行序（幂等），`sensor_cal_fit()` 本身要求 `t[]` 严格递增。
- **温度越界**：`sensor_cal_eval()` 在 n>1 且 |t̂|>1 时把 t̂ 限幅到端点——按最近端点温度的曲线换算，不沿温度多项式外推（二次项在范围外容易发散），并置 `extrapolated`。
- **上电迁移**：FIT=1 且模型无效时，菜单线程启动时调用 `sensor_cal_fit_three_point()`，用已存 `cal_raw[]/cal_pressure[]` 自动生成模型并保存；只接受经过三点的单调二次曲线，二次非单调时不迁移、继续用三点分段线性（不做直线回退：直线不经过被舍弃的标定点，该点读数必然偏正）；保留 P98 零点，P97 可覆盖。相邻原始跨度相差悬殊（如 41,600 vs 241,470）且 B 点高于量程 38.3% 时二次非单调，保持三点换算。单调二次只在三个标定点上与迁移前读数一致，两点之间与分段线性的差别随跨度悬殊程度增大。
- **菜单栈**：P97/P96 的拟合都在菜单线程执行。FIT=1 时 `MENU_THREAD_STACK_SIZE=768`（FIT=0 仍为 384）；callgraph 实测最深 604 B（P96 收尾链 `menu_tcal_finish → app_cal_fit → sensor_cal_fit_auto → …`），加 64 B 后余 100 B。
- **温度源**：`sensor_temp.c` 的 PT100 采集（PA3/ADC_IN3）。硬件默认 PT100 接 GND、1 kΩ 上拉到 VREF(VDDA)，分压参数与通道在 `dps_board.h` 的“温度采集 PT100”一节；PT100 是 RTD 而非 NTC，若实物为 NTC 必须换表。接入后曲面模型 `n>1` 才有有效温度输入。
- **验证**：`python tools/cal_surface_ref.py --synthetic`（PC 参考）；`--csv` 可读实测数据，也可直接读板端 P96 结束时打印的 `cal: p,t,u` 行；板端自检输出 `cal selftest: PASS ...`、`cal single: PASS ...`、`cal temp grid: PASS ...`、`cal api: PASS ...`。

## 压力采集 CS1237（`cs1237.c`）

业务层不直接调用本驱动，统一经 `sensor_cs1237.c` 适配为 `sensor_ops_t`；`cs1237_init()` 只在后端 init 中被调用。两线位操作：SCLK=PF2（输出），DRDY/DOUT=PF1（输入）。DOUT 变低表示一次转换完成；第 1 个 SCLK 上升沿输出 MSB，24 个脉冲读出 24 位补码；第 25/26 个脉冲输出寄存器写状态，第 27 个脉冲把 DOUT 拉高并结束读周期。**本驱动不做寄存器配置**，使用芯片 POR 默认值：PGA=128、输出速率 10 Hz、差分通道 A、内部 REF 开启。需要改增益/速率时按规格书 2.6.7 的 46 时钟配置时序扩展（参考实现见同级目录 Pressuer_4G_Arm 工程的 `project/source/halware/src/CS1237.c`）。

- 等待就绪默认走 **PF1 下降沿 EXTI + 信号量**：`cs1237.c` 的 `s_ready_sem` 由 `interrupts.c` 的 `EXTI0_1_IRQHandler` 释放，测量线程用 `rt_sem_take()` 阻塞等待（**保留超时**，默认 `CS1237_READY_TIMEOUT_MS` = 500 ms；永久阻塞会让传感器失效时 IWDG 无法复位）。读取 24 位期间 DOUT 是数据线，必须临时关闭下降沿触发、读完清 pending 再打开。`cs1237.h` 的 `CS1237_USING_DOUT_EXTI=0` 可退回 1 ms 轮询。
- SCLK 半周期用 `rt_hw_us_delay(CS1237_SCLK_HALF_US)`（1 µs），**绝不能用** `std_delayus()`。CS1237 在上升沿移位、上升沿后约 455 ns 数据有效，因此**在 SCLK 高电平期间采样**（与原 HX710B 的低电平采样相反）。
- CS1237 数据建立：上电/PowerDown 恢复后首帧约 t1 2 ms + t2 300 ms（10 Hz），`SENSOR_READY_TIMEOUT_MS` 取 500 ms；初始化丢弃前 3 次转换做预热（约 300 ms）。
- **原始码处理**（`sensor_cs1237.c`）：
  - 保留完整 24 位原码，不做移位；CS1237 的 24 位输出均为有效数据，没有 HX710B 的全 1 错误码，因此不做原始码窗口剔除，断线/超量程交给标定换算与报警层；
  - 10 点滑窗滤波：排序后去 3 大 3 小取中间 4 点均值；连续 2 个同向超阈值（10240）样本判为真实阶跃并整窗跟随，单点毛刺由去极值剔除；读失败时窗口保持不变；
  - P99/P97 标定读取的 `sensor_get_last_raw()` 也是滤波后的原始码，确认前应等约 1 s 让窗口收敛。
- 器件资料：`../DOC/CS1237_ADC_规格书.md`（已随新工程放入 DOC）。寄存器位定义：REF_OFF=bit6、SPEED_SEL=bit5:4、PGA_SEL=bit3:2、CH_SEL=bit1:0；命令字 0x65 写、0x56 读。
- **换芯片后旧标定数据无效**：`dps_param_t.cal_raw[]`、`cal_pressure[]` 和曲面模型基于原 HX710B 板采集，换上 CS1237 后必须重新执行 P99/P97 标定并做 P98 清零，否则压力换算会明显偏差。

## 控制台 / RTT 门控

`App/Include/rtconfig.h` 中的 `DPS_USING_RTT` 是唯一开关：

- `0` —— RTT 整体编译剔除；`rt_kprintf` 格式化后丢弃；镜像最小。
- `1` —— 系统日志、调试输出、HardFault 现场全部走 **RTT 通道 0**，用 J-Link RTT Viewer 或同类工具读取。需要接 J-Link。**当前 rtconfig.h 配置为 1**。

应用代码必须包含 `App/Include/dps_rtt.h`（它按相对路径引入 `SEGGER_RTT.h`，因而在 MDK 和 EIDE 下都不依赖 include path 配置）。**不要**直接 `#include "SEGGER_RTT.h"`。

## 日志线程（`app_log.c`）

日志线程只负责**周期性状态快照**，不接管事件日志：报警跳变（`app_alarm.c`）和菜单操作（`app_menu.c`）仍直接 `rt_kprintf`。线程每 1 s 打印一行（典型 ≤ 70 字符；`RT_CONSOLEBUF_SIZE`=96，极端大数值可能被截断）：

```
L <秒>s P=<压力> W=<重量> r=<原始值> c=<标定有效> s=<饱和> a=<报警码> i=<in1><in2> R=<继电器> T=<温度>
```

采样无效时 `P=---- W=---- c=0`。`P` 是滤波后压力，`W` 始终按 P10～P13 换算（与 P9 无关）；`r` 是 CS1237 后端滑窗滤波后的原始码（完整 24 位）；`T` 是 PT100 温度（0.1 °C，如 `25.3`/`-5.0`，无效时 `--`）。数据经 `app_measure_snapshot()` 和 `sensor_get_temperature()` 快照，日志线程不访问 CS1237/ADC 总线。

**两层开关**：

| 开关 | 位置 | 行为 |
|---|---|---|
| `DPS_USING_LOG` | `rtconfig.h` | 0 = 线程整体剔除，`app_log_*` 退化为空实现；1（当前配置）= 编译进镜像 |
| `DPS_USING_RTT` | `rtconfig.h` | 必须同时为 1 才创建线程（没有控制台就没有日志）；为 0 时线程同样不创建 |
| 运行期 | `app_log_set_enabled()` 或 RTT 下行命令 | `log on` / `log off`，关闭后线程仍存活并每秒轮询命令 |

- 关闭时线程**不退出**：否则再也收不到 `log on`。这也是它优先级低（25）、周期 1 s 的原因，开销是一次 `SEGGER_RTT_HasKey()`。
- 命令按行解析（`\r`/`\n` 结束），最长 15 字符；`log` 或 `help` 打印当前状态与可用命令。
- 栈 384 B（链接器实测最深 300 B）；`DPS_USING_LOG=1 && DPS_USING_RTT=1` 时镜像约 +1.9 KB Flash / +1.7 KB SRAM（含 RTT 缓冲）。
- 已验证三种宏组合均可编译：`(RTT,LOG)` = (0,0)/(0,1)/(1,1)/(1,0) 中的常用组合（最小、仅日志代码、完整、仅 RTT）。

## 源码布局与职责

- `App/Source/` —— `main.c`（入口、复位原因、初始化顺序、测量线程）、`board.c`（RT-Thread 板级移植：SysTick、`rt_hw_board_init`、`rt_hw_us_delay`、控制台输出）、`common.c`（系统时钟、IWDG，以及后续通用外设初始化）、`interrupts.c`（NMI/SVC、EXTI0_1 中断、强定义的 HardFault）、`bsp_gpio.c`（继电器/光耦/指示灯）、`bsp_key.c`（按键消抖）、`ht1620.c`（HT1620 控制器三线位操作）、`display.c`（显示服务/ops 分发）、`display_lcm59020.c`（LCM59020 段码后端）、`display_st7567.c`（ST7567 图形后端：SPI2 端口 + u8g2）、`cs1237.c`（压力 ADC 两线位操作与时序）、`sensor.c`（传感器抽象层、三点标定换算与外推、曲面模型分发、零点减法）、`sensor_cs1237.c`（CS1237 后端：开机预热、10 点滑窗滤波）、`sensor_temp.c`（PT100 温度：ADC 轮询、去极值均值、阻值表插值、IIR）、`sensor_cal.c`（多点/温度补偿：两阶段最小二乘、在线牛顿反解、单调性/精度校验、合成数据自检）、`app_cal.c`（标定接口层：会话锁、录入校验、稳定采集步进、拟合与提交；按键菜单和以后的 485 共用）、`param.c`（参数默认值与 Flash 持久化）、`app_menu.c`（参数菜单线程、P98 零点、P99 三点标定或 P97 拟合标定与 P96 温度补偿标定的按键前端；菜单未接 LCD，日志反馈）、`app_measure.c`（P17 滤波与 P9 压力/重量换算）、`app_alarm.c`（检测/报警状态机、继电器与指示灯）、`app_log.c`（日志线程与编译期/运行期开关）
- `App/Include/` —— `rtconfig.h`（内核配置与项目功能开关）、`dps_board.h`（引脚唯一来源）、`display.h`（显示服务/ops 表）、`display_lcm59020.h`、`display_st7567.h`、`ht1620.h`、`dps_rtt.h`、`common.h`、`main.h`、`interrupts.h`、`sensor.h`、`sensor_temp.h`、`sensor_cal.h`、`app_cal.h`、各 BSP/业务头文件
- `App/u8g2/` —— u8g2 最小子集（BSD-2-Clause，保留上游头）：`u8g2.h`/`u8x8.h`、核心绘图/字体/几何/UTF-8/捕获、`u8x8_d_st7567.c`，以及从 `u8g2_fonts.c` 单独摘出的 `u8g2_font_5x7_tf.c`；**不要**把 `u8g2_fonts.c`、`u8g2_d_setup.c`、`u8g2_d_memory.c` 加进工程
- `Drivers/` —— 厂商 STD 库（18 个 `std_*.c` 全部编入，链接器丢弃未引用函数）与 CMSIS；是 `../CIU32F032_STDLib_V1.0.1/Drivers/` 的副本，升级时从上游同步并保持两套工程登记一致
- `rtthread-nano/` —— RT-Thread Nano 源码子集；**只有两套工程文件里列出的文件会被编译**（不是整棵树）
- `segger-rtt/` —— SEGGER RTT v6.73b
- `eide/` —— 仓库跟踪的 EIDE 工程、随仓库携带的器件包（`.pack/`、`.cmsis/`）、VS Code 工作区与任务；`App/MDK/` 下另有一份本地未跟踪的 EIDE 工程（产物 `App/MDK/build/`，见“构建与烧录”）
- `tools/` —— PC 端参考/校验脚本：`cal_surface_ref.py`（曲面标定合成数据自检 / CSV 拟合，可读板端 `cal: p,t,u` 行）、`lcd_map_check.py`（`display_lcm59020.c` 段码表与排布说明逐格比对）；不参与固件构建
- `App/MDK/startup.s` —— 两套构建系统共用；`Stack_Size = 0x200`（512 B，MSP，仅供中断/异常使用），`Heap_Size = 0`

## 扩展固件时的约定

- **外设资料**：任何外设实现前，先按上文查数据手册、用户手册和 SDK 示例；不要凭记忆写寄存器，也不要照搬其它 MCU 的代码。
- **新外设**：板级引脚加到 `dps_board.h`；初始化写 `xxx_init()`（通用外设在 `common.c`，板级在 `bsp_xxx.c`），在 `main()` 里按依赖顺序调用；NVIC 优先级与使能放在 `main()` 中、开中断之前。
- **中断服务程序**：在 `interrupts.c` 实现，在 `interrupts.h` 声明。
- **绝不定义** `PendSV_Handler`、`SysTick_Handler`、`HardFault_Handler` —— 它们分别由 `rtthread-nano/.../context_rvds.S` 与 `App/Source/board.c` 提供，重复定义是链接错误。
- **不要关闭** `RT_USING_LIBC`（armcc 下 `rtthread.h` 的 `va_list` 依赖它）和 `RT_USING_IDLE_HOOK`（`rt_thread_idle_sethook` 的声明来源，喂狗依赖它）。
- **IPC 已启用**（信号量/互斥量/事件/邮箱/消息队列，见 `rtconfig.h`）；`rtthread-nano/rt-thread/src/ipc.c` **已登记**在两套工程文件里，不要再加第二次。只保留用到的类型时，注释掉 `rtconfig.h` 里对应的 `RT_USING_*` 宏即可（链接器本就会丢弃未引用的 IPC 函数，宏只影响对象类型表与 TCB 字段）。无堆模式下只能用静态对象（`rt_sem_init`/`rt_mutex_init`/`rt_event_init`/`rt_mb_init`/`rt_mq_init`），`*_create`/`*_delete` 不可用。
- **代码风格**：`.clang-format` 位于 `eide/`（`App/MDK/` 下有相同副本）—— Microsoft 基础风格，4 空格缩进，不用 Tab，不限列宽，Linux 大括号风格，case 标签缩进，连续赋值对齐。沿用现有的分节注释风格（`/*---- includes ----*/`、Doxygen `@brief/@param/@retval/@note` 文件头）。如本机装有 clang-format，可执行 `clang-format --style=file:eide/.clang-format -i App/Source/*.c App/Include/*.h`（未纳入构建流程）。

## 硬件 / 调试备注

- 调试器为 J-Link，在 `2088.uvoptx` 中选中 `Segger\JL2CM3.dll`；该文件带有探针序列号（`-U<serial>`）。换探针时在 Keil 的 Options → Debug → Settings 里重新选一次。
- J-Link Commander 的 `connect`/`loadfile` 会复位目标且常常留下 halt；此后如果 RS485/串口无输出，先执行 `r` 再 `g`。
- Keil 下载只擦除被编程的扇区，参数页会保留；要清参数需整片擦除。
- 原理图核查项：CS1237 的数字接口电压必须与 MCU 一致（3.3 V），DOUT/SCLK 及上拉不得接 5 V，否则 PF1/PF2 超出手册输入上限（VDD+0.3 V）；新板需实测确认。U2 丝印型号待核实。原四位数码管的位选 PB1 驱动能力不足、段线无串联限流电阻两项，随显示驱动移除已不再涉及固件；新段码 LCD 用 HT1620 三线接口，PB3~PB5 只作数字信号，不涉及上述驱动能力/限流问题。第二版 ST7567 使用 SPI2（PB8=SCK、PB7=MOSI）和 GPIO（PB6=CSB、PA15=A0、PB1=RST），当前是占位，第二版原理图确认后只改 `dps_board.h`；上板需核对 CSB 极性、3.3 V 供电、对比度和列偏移。PT100 温度采集当前按 PA3/ADC_IN3、PT100 接 GND、1 kΩ 上拉到 VREF(VDDA) 的假设实现，原理图确认后只改 `dps_board.h` 的“温度采集 PT100”一节；分压上端必须与 ADC 参考同源，否则比值法换算会引入固定误差。
