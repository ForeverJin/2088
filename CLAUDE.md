# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目定位

**Digital Pressure Switch** 的固件工程，目标器件 **CIU32F032x8**（CEC 华大，Cortex-M0+，无 FPU，64 KB Flash / 6 KB SRAM），内核 **RT-Thread Nano v4.1.1**，控制台为 **SEGGER RTT**。

当前已实现：内核移植层、系统时钟、IWDG、SysTick 节拍、RTT 控制台、HardFault 打印、板级 I/O（继电器/光耦输入/指示灯/按键/四位数码管）、HX710B 压力 ADC 位操作驱动、传感器抽象层与三点标定压力换算、P1～P18 参数的 Flash 掉电保持、参数设置菜单、测量处理与检测/报警业务层（P17 滤波、P9 压力/重量换算、E.1～E.5、P18 继电器、指示灯）、日志线程（周期状态输出，编译期与运行期双开关）。

**尚未实现**：Modbus/RS485。这项业务从这份基线增量开发。

资料位置（工程根同级目录，不是仓库内）：

- `../DOC/CIU32F032x6x8数据手册_V1.5.md` —— 引脚分配与复用、电气参数、封装
- `../CIU32F032_STDLib_V1.0.1/CIU32F032 STD用户手册.chm` —— 寄存器级手册
- `../DOC/硬件连接说明.md` —— 原理图网络名对照、全引脚分配、有效电平、图纸核查项（`dps_board.h` 的依据）
- `../DOC/产品需求说明.md` —— 产品功能、P1～P18 定义、报警需求、待确认项（`param.h` 与 `app_menu.c` 的依据）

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
| Keil MDK（AC5 + MicroLib，C99，`--split_sections`） | `App/MDK/DigitalPressureSwitch.uvprojx` | `App/MDK/Objects/DigitalPressureSwitch.axf\|hex` |
| EIDE（VS Code） | `eide/.eide/eide.yml` | `eide/build/DigitalPressureSwitch/DigitalPressureSwitch.axf\|hex` |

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

**EIDE 构建/烧录**：用 VS Code 打开 `eide/DigitalPressureSwitch.code-workspace`，执行预定义任务 `build`、`flash`、`build and flash`、`rebuild`、`clean`（定义在 `eide/.vscode/tasks.json`）。本机没有独立的 EIDE 命令行程序，EIDE 构建只能从 VS Code 驱动。器件包已随仓库放在 `eide/.pack/` 与 `eide/.cmsis/` 下，无需联网安装。

**测试**：工程没有测试框架，也没有自动化测试。验证方式是编译干净 + 在目标板上通过 RTT 观察行为（`DPS_USING_RTT=1` 编译后用 J-Link RTT Viewer / rtt 工具连通道 0）。

**体积基线**（`DPS_USING_RTT=0`，实测）：`Code=19912 RO=1480 RW=236 ZI=3580`，约 20.9 KB Flash / 3.8 KB SRAM。明显偏离即为回归信号。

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

`main()` 的顺序同样是依赖顺序：喂狗钩子 → 复位原因 → `bsp_gpio_init()` → `bsp_key_init()` → `bsp_seg_init()` → `sensor_init(&sensor_hx710b_ops)` → `param_init()` → `app_alarm_init()`（按 P18 建立继电器初始状态）→ `app_menu_init()` → `app_log_init()` → 测量线程。

时钟细节：AHB 与 APB 均不分频，因此 PCLK = 48 MHz。**LPUART1 是例外**——它的内核时钟是 RCH 经预分频（常用 /2 ≈ 24 MHz），而 UART1/UART2 直接使用 PCLK。两者的波特率配置不能互相照抄。

### 无堆、静态线程模型

`RT_USING_HEAP` **关闭**，`rt_thread_create()` 与 `rt_malloc()` 都不可用。线程必须用 `rt_thread_init()` 配静态 TCB 和静态栈数组创建；`main.c` 文件尾有可直接复制的模板。

现有线程（优先级数字越小越高）：

| 线程 | 优先级 | 栈 | 周期 | 职责 |
|---|---|---|---|---|
| 数码管扫描 `seg` | 6 | 320 B | 2 ms/位（整帧 8 ms） | 动态扫描，业务只改显示缓存 |
| main | 10 | 384 B | — | 初始化 + 保活 |
| 菜单 `menu` | 15 | 384 B | 10 ms | 扫描按键、驱动显示、编辑/保存参数 |
| 测量 `measure` | 20 | 512 B | 100 ms | 读 HX710B、滤波/换算、报警判定、刷新正常显示 |
| 日志 `log` | 25 | 384 B | 1 s | 周期状态行到 RTT；仅 `DPS_USING_LOG && DPS_USING_RTT` 时存在 |
| idle | 最低 | 192 B | — | 喂狗钩子 |

预算：每个 TCB 实测 120 B，每个线程栈 256–512 B 起步（一次 `rt_kprintf` 约占用 90–150 B 栈深）。`RT_MAIN_THREAD_STACK_SIZE` 已因初始化调用链从 256 提到 384，不要随意调回。

所有等待必须使用阻塞接口（`rt_thread_mdelay`、`rt_sem_take` 等）。任何线程如果裸自旋等标志、始终不让出 CPU，就会饿死 idle。

### 延时：不要用 `std_delayus()` / `std_delayms()`

厂商的 `std_delayus()`/`std_delayms()` 直接改写 SysTick 装载值，会破坏 RT-Thread 的 1 ms 节拍（调度与喂狗都受影响）。`board.c` 用 `rt_hw_us_delay()` 覆盖了内核的 `RT_WEAK` 空实现（NOP 忙等，按 48 MHz 粗标定），位操作类驱动（如 HX710B）只用它；毫秒级等待一律 `rt_thread_mdelay()`。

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

- 每次保存写**非活动槽**，记录 = 16 B 头（magic/version/size/sequence/crc）+ 96 B 数据 = 112 B；序号递增 + CRC32（覆盖整条记录，计算时 crc 字段按 0）。写后回读比对，成功才切换活动槽；擦写中掉电则上电回退到旧槽，两槽都坏才回落默认值。当前 `PARAM_VERSION` = 3。
- **版本迁移**：加载时识别旧布局并按旧长度分段校验 CRC，字段原样搬入新结构，`param_init()` 随后自动 `param_save()` 改写成当前版本；迁移写失败只影响落盘，本次运行的 RAM 参数仍然有效，下次上电重试。新增布局版本时按同样方式保留旧版读取路径，否则升级会丢参数。现有旧布局：
  - **v1**（version=1、size=68、整条 84 B）：只有 P1～P18，标定与零点字段清零，设备回到未标定状态；
  - **v2**（version=2、size=92、整条 108 B）：含三点标定，仅新增的 `zero_offset` 清零，标定数据保留。
- 写前解锁目标页所在的 WRP 位（`FLASH_SINGLE_WRP_SIZE` = 8 KB 一位，1 = 不保护），写完恢复原 WRP 并重新上锁；不要改成无条件清 WRP。
- P8 是“保存全部参数”命令，**不是持久化字段**，`dps_param_t` 里没有它。
- 结构体末尾的 `cal_raw[3]` / `cal_pressure[3]` 是三点标定数据（压力单位 0.01 MPa），由 P99 菜单写入；有效性由 `sensor_calibration_valid()` 按“压力递增 + 原始值单调 + 跨度足够”推导，不存标志位，默认全 0 即无效。
- `zero_offset` 是 P98 写入的零点（DIFF，单位 0.01 MPa），`sensor_read()` 在三点换算后整体减去；P99 标定完成时自动清零。P98 是动作命令，**不改变结构体编号**，只写这个字段。
- 字段顺序/类型变化会改变掉电存储格式，必须同时递增 `param.c` 的 `PARAM_VERSION`；记录大小必须保持 4 字节整数倍（有编译期断言）。
- `param_save()` 同步阻塞约 3–5 ms，不可在中断中调用，当前为单写者（菜单线程）。
- 默认值在 `param.c` 的 `s_defaults`（说明书明确的 P3/P4=2、P18=0，其余未给出项为 0 并标注待确认）；**修改参数范围/步长只改 `app_menu.c` 的 `s_menu_items[]`，改默认值只改 `s_defaults`**。
- 改 IROM 大小必须在 `uvprojx` 的 `IROM`/`OCR_RVCT4` 与 `eide.yml` 的 `mem.size` 两处同步；如果恢复成 `0x10000`，链接出的代码可能覆盖参数页。

## 板级 I/O（`dps_board.h` 是引脚的唯一来源）

所有引脚宏集中在 `App/Include/dps_board.h`，与原理图网络名一一对应；驱动层只引用这里的宏，改硬件先改该文件。有效电平也是由原理图推导的，写驱动时不要按“高电平有效”的直觉改：

- 继电器 JQ1（PA2）：高电平吸合
- 光耦输入 IO_INPUT1/2（PA0/PA1）：导通时引脚为低
- 按键 KEY1–KEY4（PA3–PA6）：按下为低，外部 10k 上拉，内部不再开上拉
- 指示灯 LED2–LED4（PA7/PA8/PB0）：低电平点亮
- 数码管：共阳位驱动（PNP Q4–Q7），位选与段线均低有效

输出初始化约定：先写 ODR 再切输出模式，保证上电瞬间继电器不误吸合、灯不闪；初始化后继电器释放、指示灯全灭。

## 数码管 / 按键 / 菜单

- `bsp_seg.c`：内部静态线程（优先级 6）每 2 ms 切换一位，整帧 8 ms（125 Hz）。扫描顺序是“关全部位选 → 更新段线 → 开当前位”。`seg_buffer[]`/`seg_dp_mask` 由写者关中断整体更新，业务只调 `bsp_seg_show_number_fixed()`（固定小数、整数位补 0，压力用它）/ `bsp_seg_show_number_fixed_edit()`（选中位闪烁，空白高位在开相补 0，参数页/P99 用）/ `bsp_seg_show_number_fixed_mask()`（按位消隐，内部复用）/ `bsp_seg_show_number_dp()` / `bsp_seg_show_digits()` / `bsp_seg_show_text()`（支持 0~9、P/E、A/B/C、负号）。若上板发现四位整体镜像，按注释调整 `seg_digits[]` 的顺序，菜单逻辑不用改。
- `bsp_key.c`：`bsp_key_scan()` 由调用方周期驱动（菜单线程 10 ms），连续 3 次采样一致才认账（约 30 ms）。提供稳定电平 `bsp_key_is_down()` 和读后清除的按下事件 `bsp_key_pressed_event()`。
- `app_menu.c`：密码页 + 参数设置页状态机。正常显示 →（短按 SET/菜单键）密码页 `P01…P99`（连续编号，UP/DOWN 逐个选择；其中只有 P1～P18、P8、P98、P99 有定义，P19～P97 可选中但 CONFIRM 不执行动作）；CONFIRM 进入参数页或执行动作项；密码页短按 SET 返回正常显示，长按 CONFIRM 或 30 s 超时返回正常显示。参数页 SET 选位（范围由 `max_value` 决定），UP/DOWN 按选中位增减，CONFIRM 写回参数并**立即 `param_save()`**，**成功后直接回密码页（不再显示 `1`）**，失败显示 `E-1`/`E-2` 约 800 ms 后回密码页；长按 CONFIRM 或 30 s 超时返回正常显示。UP/DOWN 按住 500 ms 后每 100 ms 连发。
- **P98 零点清零**：密码页选 P98 后 CONFIRM，采集当前压力存为 `zero_offset` 并**自动 `param_save()`**；未标定 `E-4`、采样超时 `E-3`、保存失败 `E-1`/`E-2`，结果提示后回密码页。零点不改变三点标定数据，只做整体平移。
- **P99 三点标定**（对照量产参考工程的操作习惯）：密码页选 `P99` 后 CONFIRM 进入；每点先显示 `A`/`B`/`C` 约 1 秒，随后显示该点压力（0.01 MPa，两位小数）。**SET 选位**（个分位→十分位→个位→十位循环），**UP/DOWN 按选中位增减**（1/10/100/1000，即 0.01/0.10/1.00/10.00 MPa，越界不动作），**CONFIRM 取 `sensor_get_last_raw()` 并进入下一点**。第 3 点 CONFIRM 后统一校验压力递增 + 原始值单调（允许反相）+ 相邻跨度 ≥ 1000，通过才整体写回参数、清零 `zero_offset` 并**自动 `param_save()`**，**成功后直接回密码页（不再显示 `1`）**；失败 `E-4` 不写 RAM/Flash；采样失败提示 `E-3` 并停留在当前点，恢复后可重试。标定用局部缓冲，长按 CONFIRM 取消并回正常显示，原标定不变；**标定页不参与 30 s 超时**。
- **参数页 CONFIRM 立即 `param_save()` 写 Flash**；P8 保留为“保存全部”的快捷命令。选位范围由 `max_value` 的位数决定：≤9 仅个位，≤99 个位/十位，≤999 个位/十位/百位，≤9999 四位；2 位小数参数按 0.01 存储，对应 0.01/0.10/1.00/10.00。SET 在密码页返回正常显示，在参数页/P99 标定页作为“移位”键；CONFIRM 在参数页保存并回密码页，在 P99 标定页确认当前点。
- 测量线程通过 `app_menu_set_normal_value(value, decimals, valid)` 更新正常显示值（内部关中断更新，避免撕裂）；`valid=false`（未标定/采样超时）显示 `----`；菜单打开期间该值不显示。正常显示态有报警锁存时优先显示 `E.1`～`E.5`（见 `app_alarm_display_code()`），短按确认键触发 `app_alarm_confirm()` 手动恢复。
- P5/P6/P16 以 2 位小数编辑（存储单位 0.01），P1/P2/P3/P4/P7/P9～P15/P17/P18 为整数；范围与显示小数位集中在 `s_menu_items[]`，选位位数由 `max_value` 推导。
- 按键业务映射集中在 `app_menu.h` 的 `APP_MENU_KEY_*` 四个宏，原理图未标注业务名称，实物核对后只改宏。

## 测量处理与检测/报警（`app_measure.c` / `app_alarm.c`）

测量线程的处理链：`sensor_read()` → `app_measure_update()` → `app_alarm_update()` → `app_menu_set_normal_value()`。两个模块都**不建线程**、不访问总线；报警状态机只由测量线程推进，菜单线程仅投递手动恢复请求并读取显示码。

- `app_measure.c`：P17 一阶低通（Q16 定点，`tau = P17 × 20 ms`，`Ts = APP_MEASURE_PERIOD_MS = 100 ms`，P17=0 直通）、P9 选择压力/重量、P1/P2 灵敏度换算。重量公式 `m_kg = P × D² × n / 1249`、`W_kg = m_kg × P12/1000 − P13`，显示 `W_kg/10`（0.01 t）；1249 由 π/4 ÷ 9.80665 推得，误差 < 0.5%。
- 存储单位：P5/P6 为 0.01 个工程单位（0.01 MPa 或 0.01 t），P16 恒为 0.01 MPa，P12 为千分比倍率（1000=1.0），P13 为 kg。**阈值参数为 0 表示该功能关闭**——默认值全 0，否则一上电就报警。
- `app_alarm.c`：E.1/E.2 在检测输入由断到通的瞬间取基准，偏差超过 P1/P2 换算出的阈值并持续 P3/P4 秒触发；E.3/E.5 始终检测，E.4 仅在任一检测输入有效时检测（避免待机低压误报）。E.3/E.4 比较当前工程量，E.5 恒比较压力。E.3/E.4/E.5 固定确认 300 ms、回差为阈值 1/16。
- 恢复：P7=1 条件消失即清除；P7=0 保持锁存，正常显示态短按确认键清除（`app_alarm_confirm()` 只投递请求，实际清除在测量线程）。触发即撤防，必须等条件先消失才重新武装，避免原因未消失时反复报警。
- 输出：任一报警 → 继电器动作（P18=0 常闭：正常吸合、报警释放；P18=1 常开：正常释放、报警吸合），复位后线圈默认释放。指示灯 `APP_ALARM_LED_RUN/DETECT/OVERLOAD` 对应 LED2/LED3/LED4，映射集中在 `app_alarm.h`，待面板核对。
- 显示优先级 E.1 > E.2 > E.5 > E.3 > E.4；正常显示态显示 `E.n`。菜单打开期间不显示报警码，也不处理手动恢复。
- 采样无效（超时/未标定）时不建基准、不判定新报警、不自动清除已锁存报警。P9 切换会改变检测所用单位，`app_alarm_update()` 检测到模式变化即作废旧基准。
- 这些算法口径是工程约定（说明书 Q-01～Q-14 未定义）：改判定时序/优先级只动 `app_alarm.c`，改换算只动 `app_measure.c`。

## 传感器抽象层（`sensor.c` / `sensor_hx710b.c`）

- `sensor_ops_t` 把具体 ADC 与业务隔开；`sensor_init(&sensor_hx710b_ops)` 绑定后端并初始化芯片，`sensor_read()` 返回原始值/压力（0.01 MPa）/`calibrated`/`saturated`。
- **单读者约定**：只有测量线程访问 HX710B 总线。P99 标定只读 `sensor_get_last_raw()` 维护的最近原始值快照（1 s 内有效），不要从菜单线程或其它线程直接调用 `hx710b_*`，否则会与测量线程争用 SCK/DOUT。
- 三点换算为分段线性，使用 `int64_t` 中间量（原始差 × 压力差会超 32 位），除法带符号四舍五入；**范围外不再夹紧**，按最近一段斜率外推（与量产参考工程 `CalPressur()` 一致），`saturated` 仅表示原始值超出三点标定跨度，供日志观察。原始值允许随压力上升或下降，标定校验按实际方向判断单调性。
- 换算结果再减去 `param->zero_offset`（P98 零点）后返回；`sensor_raw_to_pressure()` 本身不减零点，P98 采集用的就是未平移的值。
- 标定数据存在 `dps_param_t` 末尾，sensor 层不拥有存储；菜单是唯一写者，sensor 读取时关中断快照 6 个字段。

## HX710B 压力采集（`hx710b.c`）

业务层不直接调用本驱动，统一经 `sensor_hx710b.c` 适配为 `sensor_ops_t`（固定 A 通道增益 128）；`hx710b_init()` 只在后端 init 中被调用。两线位操作：SCK=PF2（输出），DOUT=PF1（输入，外部 5.1k 上拉到 5 V）。DOUT 变低表示一次转换完成；读 24 位补码后补 1/2/3 个脉冲选择**下一次**转换的通道/增益（`HX710B_NEXT_A_GAIN128` / `B_GAIN32` / `A_GAIN64`）。所以改增益后第一次读到的仍是旧增益结果，业务侧应丢弃一次。

- 等待就绪默认走 **PF1 下降沿 EXTI + 信号量**：`hx710b.c` 的 `s_ready_sem` 由 `interrupts.c` 的 `EXTI0_1_IRQHandler` 释放，测量线程用 `rt_sem_take()` 阻塞等待（**保留超时**，默认 `HX710B_READY_TIMEOUT_MS` = 400 ms；永久阻塞会让传感器失效时 IWDG 无法复位）。读取 24 位期间 DOUT 是数据线，必须临时关闭下降沿触发、读完清 pending 再打开。`hx710b.h` 的 `HX710B_USING_DOUT_EXTI=0` 可退回 1 ms 轮询。
- SCK 半周期用 `rt_hw_us_delay(HX710B_SCK_HALF_US)`，**绝不能用** `std_delayus()`。采样点在 SCK 拉低之后，与量产参考工程（`参考/Core/Src/HX710B.c`）一致。
- **原始码处理**（`sensor_hx710b.c`，逐条对齐参考工程）：
  - 保留完整 24 位原码，不做任何移位（参考工程明确“不再 >>10”，只有更早的 51/三屏工程做过 `>>10`）；
  - 开机预热丢弃前 3 次转换（每次超时 200 ms），避免首帧不稳定值进入测量；
  - 有效窗口 `(-500<<10, 8192<<10)`，超窗按读取失败处理；
  - 10 点滑窗滤波：排序后去 3 大 3 小取中间 4 点均值；连续 2 个同向超阈值（10240）样本判为真实阶跃并整窗跟随，单点毛刺由去极值剔除；读失败时窗口保持不变；
  - P99 标定读取的 `sensor_get_last_raw()` 也是滤波后的原始码，确认前应等约 1 s 让窗口收敛。
- 仓库没有 HX710B 器件手册，协议按 HX710 系列通用时序实现，首次上板必须实测波形核对；不符时只改 `hx710b.c` 的移位/附加脉冲部分。
- `hx710b_power_down()` 把 SCK 保持高 100 µs 进入掉电，`hx710b_power_up()` 拉低唤醒（约 100–400 ms 后首帧就绪）。

## 控制台 / RTT 门控

`App/Include/rtconfig.h` 中的 `DPS_USING_RTT` 是唯一开关：

- `0`（默认）—— RTT 整体编译剔除；`rt_kprintf` 格式化后丢弃；镜像最小。
- `1` —— 系统日志、调试输出、HardFault 现场全部走 **RTT 通道 0**，用 J-Link RTT Viewer 或同类工具读取。需要接 J-Link。

应用代码必须包含 `App/Include/dps_rtt.h`（它按相对路径引入 `SEGGER_RTT.h`，因而在 MDK 和 EIDE 下都不依赖 include path 配置）。**不要**直接 `#include "SEGGER_RTT.h"`。

## 日志线程（`app_log.c`）

日志线程只负责**周期性状态快照**，不接管事件日志：报警跳变（`app_alarm.c`）和菜单操作（`app_menu.c`）仍直接 `rt_kprintf`。线程每 1 s 打印一行（≤ 59 字符，受 `RT_CONSOLEBUF_SIZE`=64 限制）：

```
L <秒>s P=<压力> W=<重量> r=<原始值> c=<标定有效> s=<饱和> a=<报警码> i=<in1><in2> R=<继电器>
```

采样无效时 `P=---- W=---- c=0`。`P` 是滤波后压力，`W` 始终按 P10～P13 换算（与 P9 无关）；`r` 是 HX710B 后端滑窗滤波后的原始码（完整 24 位）。数据经 `app_measure_snapshot()` 关中断拷贝，日志线程不访问 HX710B 总线。

**两层开关**：

| 开关 | 位置 | 行为 |
|---|---|---|
| `DPS_USING_LOG` | `rtconfig.h` | 0 = 线程整体剔除，`app_log_*` 退化为空实现；1（默认）= 编译进镜像 |
| `DPS_USING_RTT` | `rtconfig.h` | 必须同时为 1 才创建线程（没有控制台就没有日志）；为 0 时线程同样不创建 |
| 运行期 | `app_log_set_enabled()` 或 RTT 下行命令 | `log on` / `log off`，关闭后线程仍存活并每秒轮询命令 |

- 关闭时线程**不退出**：否则再也收不到 `log on`。这也是它优先级低（25）、周期 1 s 的原因，开销是一次 `SEGGER_RTT_HasKey()`。
- 命令按行解析（`\r`/`\n` 结束），最长 15 字符；`log` 或 `help` 打印当前状态与可用命令。
- 栈 384 B（链接器实测最深 300 B）；`DPS_USING_LOG=1 && DPS_USING_RTT=1` 时镜像约 +1.9 KB Flash / +1.7 KB SRAM（含 RTT 缓冲）。
- 已验证四种宏组合均可编译：`(RTT,LOG)` = (0,1)/(1,1)/(1,0)。

## 源码布局与职责

- `App/Source/` —— `main.c`（入口、复位原因、初始化顺序、测量线程）、`board.c`（RT-Thread 板级移植：SysTick、`rt_hw_board_init`、`rt_hw_us_delay`、控制台输出）、`common.c`（系统时钟、IWDG，以及后续通用外设初始化）、`interrupts.c`（NMI/SVC、EXTI0_1 中断、强定义的 HardFault）、`bsp_gpio.c`（继电器/光耦/指示灯）、`bsp_key.c`（按键消抖）、`bsp_seg.c`（数码管扫描线程与显示格式化）、`hx710b.c`（压力 ADC 位操作）、`sensor.c`（传感器抽象层、三点标定换算与外推、零点减法）、`sensor_hx710b.c`（HX710B 后端：开机预热、异常码剔除、10 点滑窗滤波）、`param.c`（参数默认值与 Flash 持久化）、`app_menu.c`（参数菜单线程、P98 零点与 P99 标定）、`app_measure.c`（P17 滤波与 P9 压力/重量换算）、`app_alarm.c`（检测/报警状态机、继电器与指示灯）、`app_log.c`（日志线程与编译期/运行期开关）
- `App/Include/` —— `rtconfig.h`（内核配置）、`dps_board.h`（引脚唯一来源）、`dps_rtt.h`、`common.h`、`main.h`、`interrupts.h`、`sensor.h`、各 BSP/业务头文件
- `Drivers/` —— 厂商 STD 库（18 个 `std_*.c` 全部编入，链接器丢弃未引用函数）与 CMSIS；是 `../CIU32F032_STDLib_V1.0.1/Drivers/` 的副本，升级时从上游同步并保持两套工程登记一致
- `rtthread-nano/` —— RT-Thread Nano 源码子集；**只有两套工程文件里列出的文件会被编译**（不是整棵树）
- `segger-rtt/` —— SEGGER RTT v6.73b
- `eide/` —— EIDE 工程、随仓库携带的器件包（`.pack/`、`.cmsis/`）、VS Code 工作区与任务
- `App/MDK/startup.s` —— 两套构建系统共用；`Stack_Size = 0x200`（512 B，MSP，仅供中断/异常使用），`Heap_Size = 0`

## 扩展固件时的约定

- **外设资料**：任何外设实现前，先按上文查数据手册、用户手册和 SDK 示例；不要凭记忆写寄存器，也不要照搬其它 MCU 的代码。
- **新外设**：板级引脚加到 `dps_board.h`；初始化写 `xxx_init()`（通用外设在 `common.c`，板级在 `bsp_xxx.c`），在 `main()` 里按依赖顺序调用；NVIC 优先级与使能放在 `main()` 中、开中断之前。
- **中断服务程序**：在 `interrupts.c` 实现，在 `interrupts.h` 声明。
- **绝不定义** `PendSV_Handler`、`SysTick_Handler`、`HardFault_Handler` —— 它们分别由 `rtthread-nano/.../context_rvds.S` 与 `App/Source/board.c` 提供，重复定义是链接错误。
- **不要关闭** `RT_USING_LIBC`（armcc 下 `rtthread.h` 的 `va_list` 依赖它）和 `RT_USING_IDLE_HOOK`（`rt_thread_idle_sethook` 的声明来源，喂狗依赖它）。
- **IPC 已启用**（信号量/互斥量/事件/邮箱/消息队列，见 `rtconfig.h`）；`rtthread-nano/rt-thread/src/ipc.c` **已登记**在两套工程文件里，不要再加第二次。只保留用到的类型时，注释掉 `rtconfig.h` 里对应的 `RT_USING_*` 宏即可（链接器本就会丢弃未引用的 IPC 函数，宏只影响对象类型表与 TCB 字段）。无堆模式下只能用静态对象（`rt_sem_init`/`rt_mutex_init`/`rt_event_init`/`rt_mb_init`/`rt_mq_init`），`*_create`/`*_delete` 不可用。
- **代码风格**：`.clang-format` 位于 `eide/` —— Microsoft 基础风格，4 空格缩进，不用 Tab，不限列宽，Linux 大括号风格，case 标签缩进，连续赋值对齐。沿用现有的分节注释风格（`/*---- includes ----*/`、Doxygen `@brief/@param/@retval/@note` 文件头）。

## 硬件 / 调试备注

- 调试器为 J-Link，在 `DigitalPressureSwitch.uvoptx` 中选中 `Segger\JL2CM3.dll`；该文件带有探针序列号（`-U<serial>`）。换探针时在 Keil 的 Options → Debug → Settings 里重新选一次。
- J-Link Commander 的 `connect`/`loadfile` 会复位目标且常常留下 halt；此后如果 RS485/串口无输出，先执行 `r` 再 `g`。
- Keil 下载只擦除被编程的扇区，参数页会保留；要清参数需整片擦除。
- 原理图核查项（详见 `../DOC/硬件连接说明.md` 第 9 节）：PB1（M4 位选）是 0.5 mA 低驱却经 1k 驱动 Q4；段线无串联限流电阻；HX710B 的 DOUT/SCK 上拉到 5 V 而 MCU 为 3.3 V（超出数据手册表 4-1 的 VDD+0.3 V），U2 丝印型号待核实。这些是硬件问题，固件侧只能规避，不能修复。
