# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目定位

**2088** 的固件工程，目标器件 **CIU32F032x8**（CEC 华大，Cortex-M0+，无 FPU，64 KB Flash / 6 KB SRAM），内核 **RT-Thread Nano v4.1.1**，控制台为 **SEGGER RTT**。

当前已实现：RT-Thread Nano 移植（时钟/IWDG/SysTick/RTT/HardFault）、板级 I/O、分层显示（菜单状态机 → 页面模型 → 显示服务 → 屏幕后端；后端由 `DPS_DISPLAY_PANEL` 条件编译选择，现有 LCM59020 段码屏（HT1620）后端并预留 ST7567 128×64 点阵屏后端，菜单逻辑与主值显示逻辑不随屏变化）、压力 ADC 采集与传感器抽象（JHM1400F 硬件 SPI1；曲面模型换算，内部压力单位 kPa）、GX1832 单总线温度采集、标定接口层 `app_cal`（会话、校验、稳定采集、拟合、提交；按键菜单与 485 共用）与 P96 温度补偿标定、P97 单温度多点拟合、P1～P3/P9～P15/P17 Flash 持久化、参数菜单（菜单状态经 `display_screen_show()` 显示、RTT 同步日志）、测量处理（P17 滤波 / P9 压力/重量换算 / P1 显示单位与 P2 小数位）、日志服务（并入菜单线程）、**RS485 / Modbus RTU 从站（UART2 + 独立 485 线程；寄存器表为草案 v0，含 485 标定前端）**。各层职责与关键约定见下文对应章节。**报警逻辑（E.3～E.5）、指示灯驱动、继电器输出与两路光耦输入（原 E.1/E.2 防挤压）均已按项目需求删除。**

**尚未实现**：正式 Modbus 寄存器表（协议文档未定，当前为草案 v0，见 `../DOC/Modbus寄存器表_2088_草案.md`）。

资料位置（工程根同级目录，不是仓库内）：

- `../CIU32F032_STDLib_V1.0.1/CIU32F032 STD用户手册.chm` —— 寄存器级手册
- `../CIU32F032_STDLib_V1.0.1/Drivers/Lib/{Include,Source}/std_*.{h,c}` —— 厂商 STD 驱动源码（本工程 `Drivers/Lib/` 的上游原件）
- `../CIU32F032_STDLib_V1.0.1/Projects/<外设>/<案例>/` —— 每个外设的可编译官方示例
- `../DOC/CS1237_ADC_规格书.md` —— CS1237 压力 ADC 用户手册（已从新板固件移除，仅作历史资料）
- `../DOC/JHM1400F_SDK/` —— JHM1400F 压力 ADC 资料：`JHM1400F_Datasheet.md`（SPI 时序 6.3 节、命令集 6.5 节、状态字 6.4 节）、`JHM1400F_例程使用说明.md`、两个 STM32 硬件 SPI 例程（`Src/jhm.c` 是 `jhm1400.c` 命令流程的蓝本）
- `../DOC/HT1620_HT1620G.md`、`../DOC/LCM59020_段码排布说明.md` —— 新板段码屏的控制器/玻璃资料（见 `ht1620.c` / `display_lcm59020.c`）；`../DOC/TM1622B_规格书.md` 为上一版显示板（TM1622B）资料，`../DOC/ZKYD-COG12864B-035.md` 是屏幕 B（ST7567 128×64 点阵屏）的模组资料（后端 `display_st7567.c` 已预留、未启用，见“显示层”一节），`参考/u8g2-master/` 是它所用的 u8g2 上游参考；当前硬件上用不到这两份
- `../原理图/屏幕59020/` —— `2088GTTRS485-1.SchDoc`（显示板）+ `2088GTTRS485-1_原理图说明.md`、`2088GTTRS485.SchDoc`（主控板）+ `2088GTTRS485_原理图说明.md`（2026-12-07 修订版）；段表/引脚以这两份说明和 SchDoc 为准
- `../DOC/Modbus寄存器表_2088_草案.md` —— 485 寄存器表草案 v0。**以 `app_modbus.c` 的 `s_regs[]` 为准**：文档 3.1/3.2 中“0x0003、0x0010~0x0014 未映射”的说法已过时（固件已映射重量与 P9~P13），3.5“4G 移植参数”与 3.6“报警判定”在当前固件中没有对应实现（P4/P7/P8/P11/P31/P32 不在 `dps_param_t` 中）；正式协议到了改表和文档，引擎不动。同平台的完整参考实现见 `d:/software/huqiyang_git/MiGan/DOC/Modbus寄存器表.md`

> 原工程的 `../DOC/硬件连接说明.md`、`../DOC/产品需求说明.md`、`../DOC/CIU32F032x6x8数据手册_V1.5.md`、`../DOC/多点标定与温度补偿算法.md` **未随新工程保留**。`dps_board.h` 的引脚/有效电平、`param.h` 的参数定义目前只能从代码注释反推；若补回这些文档，请同步更新本节及正文引用。查引脚复用时，同级项目里有一份数据手册可用：`d:/software/huqiyang_git/MiGan/DOC/CIU32F032x6x8数据手册_V1.5.md`（表 3-2 端口复用功能映射）。

仓库内 `README.md`（构建/使用说明）与 `architecture.md`（架构拆解）可作背景阅读，但部分内容已落后于代码，**不要直接引用其中的数字**：README 仍写 `DPS_USING_RTT` 默认 0（现为 1）、CS1237 迁移前的体积基线，开头仍称“尚未包含 Modbus/RS485”（实际已实现），并保留数码管/`bsp_seg_*`/`app_menu_set_normal_value()`/HX710B 的历史段落；`architecture.md` 是 HX710B 时代的拆解（文件头已标历史）。参数布局以代码为准（当前 `PARAM_VERSION=10`）。与代码冲突时一律以代码为准。

## 外设开发：先查数据手册和 SDK（强制）

实现或调试任何外设之前，先查官方资料，不要凭记忆、也不要按 STM32/GD32 的习惯猜寄存器：

- `../CIU32F032_STDLib_V1.0.1/Drivers/Lib/{Include,Source}/std_*.{h,c}` —— 厂商 STD 驱动源码，是本工程 `Drivers/Lib/` 的上游原件。调用前先读 API 声明与实现，确认参数含义、中断/状态标志的清除顺序。
- `../CIU32F032_STDLib_V1.0.1/Projects/<外设>/<案例>/` —— 每个外设都有可编译的官方示例（ADC、COMP、CRC、DMA、EXTI、FLASH、GPIO、I2C、IRTIM、IWDG、LPTIM、LPUART、PMU、RCC、RTC、SPI、TIM、UART）。新外设从最接近的案例改，不要从零写。

推荐顺序：数据手册确认引脚/电气 → `std_*.h` 找 API，必要时读 `std_*.c` 看寄存器操作顺序 → 对照 `Projects/` 示例核对时钟使能、GPIO 复用、NVIC、DMA、低功耗 → 按本工程约定移植（无堆、静态线程、阻塞等待）。

CIU32F032 的外设命名（LPUART、IRTIM、COMP）与 STM32/GD32 不同，不要套用其它 MCU 的代码。资料冲突时：电气/引脚参数以数据手册为准，API 行为以 SDK 实现为准，并在代码注释中记录差异。

## 构建与烧录

两套并行的构建系统编译同一份源码，**必须保持同步**。

> 路径约定：本文命令以仓库根 `Template/` 为当前目录。若会话从 `App/MDK/` 启动（本仓库的 VS Code 默认工作目录），Keil 命令直接在该目录执行，`tools/...` 与 `../DOC/...` 分别写成 `../../tools/...`、`../../DOC/...`。
>
> 配置只改 `App/Include/rtconfig.h`。`App/MDK/` 下若出现 `rtconfig.h` 副本（当前仓库中已无此文件），两套构建的包含路径都指向 `App/Include/`，该副本不参与编译。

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

**Bootloader 命令行构建**（独立镜像，入口 `0x08000000`；分区/协议/上位机见下文“Bootloader”一节）

```bash
cd "Bootloader/MDK"
"D:/keil_stm32/UV4/UV4.exe" -b 2088BL.uvprojx -j0 -o build_log.txt
```

成功判据同上；产物 `Bootloader/MDK/Objects/2088BL.axf|hex`。

**Keil 命令行烧录**

```bash
cd "App/MDK"
"D:/keil_stm32/UV4/UV4.exe" -f 2088.uvprojx -j0 -o flash_log.txt
```

成功判据：日志以 `Erase Done. Programming Done. Verify OK` 结束。

**EIDE 构建/烧录**：本机没有独立的 EIDE 命令行程序，只能用 VS Code 打开工作区后执行预定义任务 `build`、`flash`、`build and flash`、`rebuild`、`clean`（分别定义在 `eide/.vscode/tasks.json` 与 `App/MDK/.vscode/tasks.json`）。器件包已随仓库放在 `eide/.pack/` 与 `eide/.cmsis/` 下，无需联网安装。

> **仓库里有两份 EIDE 工程**：`eide/.eide/eide.yml`（工作区 `eide/2088.code-workspace`，跟踪在仓库中，含随仓库携带的 `.pack/`、`.cmsis/`）和 `App/MDK/.eide/eide.yml`（工作区 `App/MDK/2088.code-workspace`，产物在 `App/MDK/build/2088/`，2026-11-26 已构建通过；该文件现已随仓库跟踪）。两份工程的 `virtualFolder` 相互独立，新增 `.c` 文件必须按**当前实际打开的工程**登记；不确定用哪份时两处都加，避免 `L6218E: Undefined symbol`。`App/MDK/.cmsis/` 是 EIDE 生成的器件缓存（大量文件），不要提交。

> **EIDE Target（切屏开关）**：两份 EIDE 工程各有两个 Target，用工具栏的目标按钮选择：`2088` = 段码屏（`-D DPS_DISPLAY_PANEL=0`），`2088_ST7567` = 点阵屏（`-D DPS_DISPLAY_PANEL=1`，另带 u8g2 包含路径）。两者只有 `defineList` / `incList` 不同，其余工具链、存储布局、下载配置必须保持一致（改了一个要同步另一个）。Keil 只有一个 Target，切屏改 `rtconfig.h` 的 `DPS_DISPLAY_PANEL`。`DPS_DISPLAY_PANEL` 带 `#ifndef`，所以 EIDE 的 `-D` 优先于 `rtconfig.h` 的默认值；派生宏 `DPS_DISPLAY_LCM59020` / `DPS_DISPLAY_ST7567` 会 `#undef` 掉命令行定义，旧的 `-D DPS_DISPLAY_LCM59020=1` 不起作用，不要再写。`App/MDK/.eide/eide.yml` 已随仓库跟踪，但它仍是 EIDE 会写回的文件，从外部修改它的注意事项见下一段。
>
> EIDE 会把内存里的工程写回 `eide.yml`，**Reload Window 的停用阶段也会写一次**。对正在 EIDE 里打开的工程（通常是 `App/MDK/.eide/eide.yml`），“外部改完再重载”无效——改动会被停用时的写回覆盖（2026-12-08 试了两次都这样）。可行做法：写入后立刻把文件设为只读（`attrib +R`），再 Reload Window，新窗口读到新内容后尽快解除（`attrib -R`，只读期间 EIDE 存不了工程）；最稳妥还是在 EIDE 界面里改。没在 EIDE 里打开的工程（`eide/.eide/eide.yml`）可以直接改。两份工程要同步。

**测试**：工程没有测试框架，也没有自动化测试。验证方式是编译干净 + 在目标板上通过 RTT 观察行为（`DPS_USING_RTT=1` 编译后用 J-Link RTT Viewer / rtt 工具连通道 0）。标定算法另有两级自检：
- PC：`python tools/cal_surface_ref.py --synthetic`（默认模式，纯 Python，不依赖 numpy）；`python tools/cal_surface_ref.py --csv <file>` 读取 p,t,u 三列实测标定数据并输出拟合系数（与固件同口径）；板端 P96 标定结束时会逐点打印 `cal: p,t,u`，把整段 RTT 输出直接存成文件也能读；
- 板端：`DPS_USING_SENSOR_FIT=1`、`DPS_USING_CAL_SELFTEST=1`、`DPS_USING_LOG=0`（6 KB SRAM 限制；`sensor_cal.c` 对 `SELFTEST=1 && LOG=1` 有 `#error` 保护），启动后 RTT 应输出 `cal selftest: PASS ...`、`cal single: PASS ...`、`cal temp grid: PASS ...`、`cal api: PASS ...` 和 `cal bench ...`。自检构建的 main 栈是 896 B（调用链实测 788 B，512 B 不够）；
- 段码表：`python -I tools/lcd_map_check.py`（把 `display_lcm59020.c` 的映射与 `../DOC/LCM59020_段码排布说明.md` 逐格比对，当前全部接线的 111 个单元一致：8 位数码管 × 7 段 + 55 个符号）。
- 485/Modbus：板端 `DPS_MODBUS_SELFTEST=1` + `DPS_USING_LOG=0`（自检构建的 main 栈 640 B，避免与日志服务争 SRAM，`app_modbus.c` 有 `#error` 保护），启动输出 `modbus selftest: PASS`（不接主站也能跑）；联调用 USB-RS485 适配器执行 `python tools/modbus_test.py --port COMx`（冒烟：读实时/参数、写 P9 回读、越界异常），`--scan` 扫描地址与波特率，`--cal` 走一遍 485 标定（设备自采）。寄存器与示例帧（CRC 已复核）见 `../DOC/Modbus寄存器表_2088_草案.md`。
- 显示上板：把 `rtconfig.h` 的 `DPS_DISPLAY_SELFTEST` 设为 1，通用自检图应在 D1~D5 显示 `12345`、MPa 单位、全部语义图标和半量程刻度；需要逐段核对时再调用 `lcm59020_test_pattern()`（D1~D8 显示 `12345678`，点亮全部 X/S 符号，含 S22~S24）。
- 显示分层（两块屏）：`app_menu.c`、`app_menu_view.c`、`display.c`、`main.c` 必须与屏无关，改动显示相关代码后做一次语法检查——在仓库根 `Template/` 执行 `arm-none-eabi-gcc -fsyntax-only -mcpu=cortex-m0plus -mthumb -DCIU32F032 -DDPS_DISPLAY_PANEL=1 -IDrivers/CMSIS/Core -IDrivers/CMSIS/Device -IDrivers/Lib/Include -IApp/Include -Irtthread-nano/rt-thread/include -Isegger-rtt/RTT -Isegger-rtt/Config App/Source/app_menu.c App/Source/app_menu_view.c App/Source/display.c App/Source/main.c`（`arm-none-eabi-gcc` 若不在 PATH，用 EIDE 自带的 GCC，位于 `C:\Users\jy\.eide\tools\gcc_arm\bin`），四个文件应零错误；`-DDPS_DISPLAY_PANEL=2` 应触发 `display.h` 的 `#error`。

**体积基线**（Keil 命令行构建）：

| 配置 | Code | RO | RW | ZI | RAM 余量 |
|---|---|---|---|---|---|
| 默认构建（RTT=1、LOG=1、FIT=1、RS485=1，屏幕 A，`-O3`，当前配置） | 33900 | 1856 | 320 | 4768 | 1056 |
| EIDE Target `2088_ST7567`（屏幕 B，引脚为占位值，`-O3`，当前配置） | 39588 | 4144 | 344 | 5016 | 784 |
| 参考：屏幕 A `-O0`（2026-12-08 之前的默认） | 42798 | 2058 | 332 | 4772 | 1040 |
| 参考：屏幕 B `-O1` | 42072 | 4144 | 344 | 5016 | 784 |
| 参考：屏幕 B `-O0` | 50562 | 4406 | 356 | 5012 | 776 |
| `DPS_USING_LOG=0`（`-O0` 旧基线） | 43620 | 2056 | 348 | 4780 | 1016 |
| `DPS_USING_RTT=0`（`-O0` 旧基线） | 43016 | 2056 | 348 | 4564 | 1232 |
| `DPS_USING_SENSOR_FIT=0` + `DPS_USING_RS485=0`（`-O0` 旧基线） | 28164 | 1408 | 296 | 3400 | 2448 |

默认行为 2026-12-07 精简后重测：删除旧参数布局迁移、三点标定兼容路径与 Modbus 调试快照，默认构建 ROM 49344→45080（−4264 B，剩余 19432 B / 30%）；**其余三行为同日旧基线，只作量级参考**。2026-12-08 显示分层重构（段码排版从视图层下沉到段码后端）后默认构建 Code 42970→42798、ZI 4780→4772，ROM 44928 B（剩余 19584 B）。

> ROM 一列取 map 里的 `Total ROM Size (Code + RO Data + RW Data)`，它比 `Code+RO+RW` 少 260~290 B（不含不可加载段）；RAM 一列 = RW + ZI。**优化等级三处统一为 `-O3`**（Keil `<Optim>4`、两份 EIDE 工程 `level-3`；`<Optim>4` 的产物与 `armcc -O3` 逐字节等大，已验证）。改到 `-O3` 后：屏幕 A ROM 44928→35828（−9100，剩余 28684 B），屏幕 B ROM 55036→43804（−11232，剩余 20708 B）；`-O3` 相对 `-O1` 对屏幕 B 只再省 2484 B（`-O2` 与 `-O3` 几乎相同，`app_menu.o` 5916 vs 5908）。

RAM = RW + ZI，总共 6144 B。默认构建（`-O3`）剩 **1056 B（17%）**；屏幕 B（`-O3`）剩 784 B。2026-12-07 的内存裁剪（默认构建 RAM 6064→5152、Flash 48388→47272）：日志线程并入菜单线程（−568 B）、`RT_THREAD_PRIORITY_MAX` 32→8（−192 B）、关闭未用 IPC（信号量/邮箱/消息队列，−48 B）、idle 栈 192→128（−64 B）、RTT 下行 32→16（−16 B）、FIT=1 时条件编译剔除 P99 标定链（−24 B）。还可按需使用：`DPS_USING_RS485=0`（省 485 线程栈/TCB/缓冲约 700 B）；`SENSOR_CAL_T_POINTS_MAX` 7→4、`P_POINTS_MAX` 8→6（网格约 −148 B，需同步 PC 脚本与 `APP_CAL_N_MAX`）；线程栈按实测水位收紧（最多约 270 B，须先上板测水位）；`param_save()` 直接以 `s_param` 为源写 Flash（可省 `s_record` 136 B，改动掉电安全路径，风险最高）。发布版关掉日志服务和 RTT 现在只省约 0.35 KB（日志线程栈已经不存在）。已做过的小裁剪：RTT 上行缓冲 256→128、下行 64→16、关闭 `RT_USING_EVENT`（每 TCB 省 8 B）、测量栈 512→448。

**线程栈**：预算规则是 Keil `--callgraph` 的最大调用链深度 **+ 64 B**（中断栈帧 32 B 压在线程自己的 PSP 栈上，PendSV 再保存 r4-r11 的 32 B）+ 余量。**优化等级会改变每个函数的栈帧（可升可降），换等级必须重跑本节**。2026-12-08 实测（`-O3` 为当前配置）：

| 线程 | 配置的栈 | callgraph 最深 | 最深链 |
|---|---|---|---|
| 菜单 `menu`（`-O3`，两种屏相同） | 768 | **636** | 拟合链 `menu_tcal_finish → app_cal_fit → sensor_cal_fit_auto → sensor_cal_fit → cal_fit_stage2 → cal_solve → 软浮点`。`-O3` 的内联把这条链从 604 抬到 636，余量 68 B（全部线程里最紧） |
| 菜单 `menu`（点阵屏，`-O3`） | 768 | 508（显示链） | `menu_view_refresh → app_menu_view_show → display_screen_show → st7567_show_screen → st7567_draw_screen → st7567_draw_toast → … → u8g2_clip_intersection2`；加上调用方 `menu_view_tick` 16 B 也只有 524，**不再是瓶颈**（`-O0` 时它才是 656） |
| 菜单 `menu`（点阵屏，`-O1`） | 768 | 596 | 显示链为最坏；`st7567_show_screen` 经 ops 函数指针调用，Keil 的静态 callgraph 追踪不到，要手工加进链里 |
| 菜单 `menu`（点阵屏，`-O0`） | 768 | 656 | 同上 |
| 菜单 `menu`（屏幕 A，`-O0`，旧默认） | 768 | 604 | 拟合链 |
| 485 `modbus` | 448 | 268（`-O3`）/ 348（`-O0`） | `app_modbus_handle → modbus_write_multiple → modbus_exec_action → rt_kprintf`（零点清零走 `sensor_get_last_pressure()` 快照，不在本线程跑浮点） |
| main（默认） | 384 | 240（`-O3`）/ 284（`-O0`） | `main → app_modbus_init → modbus_sync_config → rt_kprintf` |
| main（自检构建） | 896 | 788（`-O0`） | `main → sensor_cal_selftest → sensor_cal_fit_auto → …` |
| 测量 `measure` | 448 | 284（`-O3`）/ 364（`-O0`） | `sensor_read → sensor_raw_to_pressure → sensor_cal_eval → 软浮点` |
| idle | 128 | 16（`-O3`）/ 32（`-O0`） | 喂狗钩子 |
| 中断（MSP 512 B） | 512 | 96 最高（SysTick） | `SysTick_Handler → rt_os_tick_callback → rt_tick_increase → rt_timer_check`；UART2 24 B、HardFault 112 B |

日志服务 `app_log_service()` 运行在菜单线程，最深 332 B（`app_log_report → rt_snprintf`），小于菜单线程的 604 B，不单独占栈；`DPS_USING_LOG=0` 或 `DPS_USING_RTT=0` 时整段条件编译剔除。

## Bootloader（`Bootloader/`，RS485 有线升级）

单槽方案：只存一套应用镜像，Bootloader 只负责“有线刷固件”。分区表唯一来源 `Bootloader/Include/bl_layout.h`（带编译期自检）；**完整协议、流程、示例帧与掉电语义见 `Bootloader/README.md`**：

| 区域 | 地址 | 大小 | 说明 |
|---|---|---|---|
| Bootloader 代码 | `0x08000000`–`0x08001DFF` | 7.5 KB | `Bootloader/MDK/2088BL.uvprojx`，IROM `0x1E00` |
| 启动记录 | `0x08001E00`–`0x08001FFF` | 512 B | `bl_record_t`：magic / length / crc32 / check |
| 应用 | `0x08002000`–`0x0800FBFF` | 55 KB | IROM 起始 `0x08002000`、大小 `0xDC00`（uvprojx 的 `<Cpu>`/`IROM`/`OCR_RVCT4` 与两份 eide.yml） |
| 参数 A/B | `0x0800FC00`–`0x0800FFFF` | 1 KB | `param.c`，地址不变 |

- **入口**（`Bootloader/Source/main.c`）：① 上电同时按住 **KEY2 + KEY3**；② 应用运行时写 Modbus 动作寄存器 **0x0022**（值 `0x5AA5`，`app_modbus.c`）：应用往 RAM 握手字 `0x200017F8` 写 `BL_HANDSHAKE_MAGIC`（`0x5AA5C0DE`）+反码并软复位，Bootloader 见“软件复位标志 + 魔数”进入升级模式（读后总是清零）；③ 以上都没有时 `bl_boot_check()` 校验启动记录（CRC32 + 向量表），通过则跳转 `APP_BASE`，否则留在升级模式。跳转前把 WRP bit0 清 0（保护 `0x08000000` 起 8 KB）。应用工程 IRAM 已缩到 `0x17F8`，把 6 KB RAM 最后 8 字节留给握手区（应用在 `app_modbus.c` 里 include `Bootloader/Include/bl_layout.h`）。仅经 485 指令进入（未按按键）时：60 s（`BL_IDLE_RETURN_MS`）没有收到 CRC 正确的帧且 `bl_flash_app_valid()` 仍成立 → 自动软复位回应用；按键入口与镜像失效时不回退。
- **提交点**：升级过程（BEGIN/DATA）不要求改记录；`END` 重算整片 CRC32 并检查向量表，全部通过才擦写启动记录。提交前任何掉电都会让上电校验失败 → 停在升级模式等重传，不变砖。
- **首次烧录采纳**：启动记录页整页空白（例如 J-Link 直接烧了 Bootloader + 应用两个 hex）且向量表合理时，按应用区最后一个非空页算长度/CRC32 并写入记录。
- **协议**（`Bootloader/Include/bl_proto.h` 文件头有完整帧格式）：自定义帧 `AA 55 | CMD | SEQ | LEN(2) | PAYLOAD | CRC16(2)`（小端，Modbus CRC16 覆盖 CMD..PAYLOAD）；命令 PING=0x01 / BEGIN=0x02 / DATA=0x03（协议 v3：128 B 密文/块、`SEQ`=块数低 8 位滚动、必须按序发送；CH340 适配器对 264 B 以上长帧会确定性插入杂散字节，故限 128；负载为 ChaCha20 密文，密钥见 `bl_crypto.h`/`chacha20.c`，与上位机 `DEFAULT_UPDATE_KEY` 一致）/ END=0x04 / REBOOT=0x05，应答 CMD|0x80、负载首字节 STATUS。RS485 半双工、8N1、固定波特率 `BL_UART_BAUD`（115200，见 `Bootloader/Include/bl_uart.h`，默认与上位机一致）。
- **上位机**：`python tools/bl_flash.py --port COM5 flash <固件>`（另有 `--ping` / `--reboot` / `--key`）。固件三种形态：**`.enc`（推荐，可外发）**= build_release.py 产出的 ChaCha20 预加密文件，工具直传密文、不需要密钥；`.hex`/`.bin` 为明文，发送时加密（基址必须 0x08002000）。应用在运行时也可先 `python tools/modbus_test.py --port COM5 [--baud 9600] --bootloader`（写 0x0022=0x5AA5）让设备自动复位进升级模式。DATA 收到 `ERR_STATE`/`ERR_RANGE`（设备中途复位）时工具自动重新 BEGIN 并从块 0 继续。
- **烧录注意**：Keil 保持 “Erase Sectors”；整片擦除会清掉 Bootloader/启动记录/参数。**改了应用后用 J-Link 直接下载新应用**：旧启动记录还在、CRC 不符 → 上电停在升级模式，用 `bl_flash.py` 刷一遍即可（`END` 重写记录），或在整片擦除后先烧 Bootloader 再烧应用。
- **组成**：Bootloader 复用 `App/Source/common.c`（系统时钟、IWDG）和 `App/Include/dps_board.h`（引脚）；不使用 RT-Thread/RTT。`bl_sys.c` 用 SysTick 1 ms 仅做时基（`SysTick_Handler` 覆盖 startup.s 弱定义），跳转前关闭。`main()` 最先 `iwdg_init()`（约 4.1 s），升级模式主循环每轮 `std_iwdg_refresh()`；跳转后应用再调 `iwdg_init()` 并由空闲线程喂狗。升级时段码屏不驱动（无显示）。`-O3` 下约 5.1 KB（`Code=4928 RO=300 RW=24 ZI=1176`，含 ChaCha20 镜像解密）。
- **EIDE**：Bootloader 只有 Keil 工程；应用新增源文件仍按下一节两处登记。

## 新增源文件的登记——最常见的链接错误

每个新增的 `.c` 文件必须在**两处**登记：

1. `App/MDK/2088.uvprojx`（加入对应分组）
2. 当前使用的 EIDE 工程（`eide/.eide/eide.yml`；若打开的是 `App/MDK/2088.code-workspace`，则是 `App/MDK/.eide/eide.yml`）的 `virtualFolder`

只改一处，另一套构建就会报 `L6218E: Undefined symbol`。注意 `eide.yml` 的 `srcDirs` 为空数组，**只有显式列在 `virtualFolder` 里的文件才会被编译**——把文件丢进源码目录本身不起作用。根 `.gitignore` 仍列着 `App/MDK/2088.uvprojx` / `2088.uvoptx`，但两者已被 git 跟踪（`.gitignore` 只影响未跟踪文件），改动照常提交。

显示后端有两个文件：`display_lcm59020.c`（屏幕 A，当前硬件）与 `display_st7567.c`（屏幕 B，已登记，未选中时被 `#if DPS_DISPLAY_ST7567` 整体剔除）；`App/u8g2/` 的 19 个源文件作为 `u8g2` 组登记在三份工程文件里（段码屏 Target 下没有任何引用，链接器整段丢弃，对体积零影响，只是多编 19 个文件）；`tm1622b.c`、`cs1237.c`、`sensor_cs1237.c` 保留在磁盘但**不登记到工程**（`tm1622b.c` 是上一版 TM1622B 显示板驱动）；新增文件（如 `ht1620.c`、`gx1832.c`、`bsp_rs485.c`、`app_modbus.c`）必须同时登记 `2088.uvprojx` 和两份 `eide.yml`。Keil 的 C 编译器 MiscControls 为 `--split_sections --diag_suppress=1`（后者压掉 u8g2 源文件“末行无换行”的 `#1-D` 警告，EIDE 工程里对应 `--diag_suppress=1 --diag_suppress=1295`），未引用的函数由链接器丢弃。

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

`main()` 的顺序同样是依赖顺序：喂狗钩子 → 复位原因 → `bsp_key_init()` → `bsp_rs485_init()` → `display_init(DISPLAY_DEFAULT_OPS)` →（可选，`DPS_DISPLAY_SELFTEST=1` 时）`display_test_pattern()` → `sensor_init(SENSOR_DEFAULT_OPS)` → `sensor_temp_init()` → `param_init()` → `app_modbus_init()` →（可选，`DPS_USING_CAL_SELFTEST=1` 时）`sensor_cal_selftest()`、`app_cal_selftest()` → `app_menu_init()` → `app_log_init()` → 测量线程。依赖关系：`bsp_rs485_init()` 必须在 `app_modbus_init()` 之前（UART2 先就绪），`app_modbus_init()` 在 `param_init()` 之后（读 P14/P15），`sensor_temp_init()` 在 `sensor_init()` 之后（后者会清空温度状态）。

时钟细节：AHB 与 APB 均不分频，因此 PCLK = 48 MHz。**LPUART1 是例外**——它的内核时钟是 RCH 经预分频（常用 /2 ≈ 24 MHz），而 UART1/UART2 直接使用 PCLK。两者的波特率配置不能互相照抄。

### 无堆、静态线程模型

`RT_USING_HEAP` **关闭**，`rt_thread_create()` 与 `rt_malloc()` 都不可用。线程必须用 `rt_thread_init()` 配静态 TCB 和静态栈数组创建；`main.c` 文件尾有可直接复制的模板。

现有线程（优先级数字越小越高；`RT_THREAD_PRIORITY_MAX=8`，main 由内核按 `MAX/3` 自动取 2）：

| 线程 | 优先级 | 栈 | 周期 | 职责 |
|---|---|---|---|---|
| main | 2（自动） | 384 B | — | 初始化 + 保活 |
| 菜单 `menu` | 3 | 512 B（FIT=0）/ 768 B（FIT=1，当前） | 10 ms | 扫描按键、编辑/保存参数、P96/P97 标定的按键前端；经 `app_menu_view`（页面模型）+ `display_screen_show()` 显示（排版在屏幕后端里）；每轮调用 `app_cal_service()` 执行 485 前端挂起的拟合，并调用 `app_log_service()` 输出日志 |
| 测量 `measure` | 4 | 448 B | 100 ms | 读压力 ADC（JHM1400F）+ GX1832 温度状态机、滤波/换算 |
| 485 `modbus` | 5 | 448 B | 1~5 ms | UART2 字节收发后的 Modbus RTU 从站：判帧、寄存器读写、参数落盘、485 标定前端（设备自采）；`DPS_USING_RS485=0` 时不存在 |
| idle | 7（自动） | 128 B | — | 喂狗钩子 |

预算：每个 TCB 实测 120 B（`RT_USING_EVENT` 关闭后），每个线程栈 256–512 B 起步（一次 `rt_kprintf` 约占用 90–150 B 栈深）。`RT_MAIN_THREAD_STACK_SIZE` 已因初始化调用链从 256 提到 384（自检构建 896），不要随意调回。栈大小的核对方法见“构建与烧录”的线程栈表：callgraph 最深调用链 + 64 B 必须小于配置的栈。

**一次采样的数据流（每 100 ms）**

```
压力 ADC 后端（JHM1400F，硬件 SPI1）：
  jhm1400.c 0xAD/0xAC → sensor_jhm1400.c 适配
  → sensor.c 曲面模型换算 − P98 零点
  → app_measure.c P17 一阶低通 + P9 压力/重量
  → app_log.c 每 500 ms（2 Hz）快照到 RTT（日志服务，运行在菜单线程，不访问总线）

配置流（菜单线程，10 ms 扫描）：bsp_key.c → app_menu.c 状态机 → param_save() → Flash A/B 槽
标定流（按键前端）：app_menu.c P96 → app_cal.c 接口层 → sensor_cal.c 拟合 → param_save()
标定流（485 前端）：app_modbus.c 标定寄存器 → app_cal.c（OWNER_HOST）→ 拟合请求交菜单线程 app_cal_service()
显示流（菜单线程）：`app_menu_view.c`（页面模型）→ `display_screen_show()` → `display.c` 服务层 → `display_lcm59020.c`（屏幕 A 后端；屏幕 B 为 `display_st7567.c`，由 `DPS_DISPLAY_PANEL` 选择）→ `ht1620.c`
485 流：UART2_IRQHandler → bsp_rs485.c 环形缓冲 → modbus 线程判帧 → app_modbus.c 引擎 → bsp_rs485_send()（DE 时序）
```

所有等待必须使用阻塞接口（`rt_thread_mdelay`、`rt_sem_take` 等）。任何线程如果裸自旋等标志、始终不让出 CPU，就会饿死 idle。

### 延时：不要用 `std_delayus()` / `std_delayms()`

厂商的 `std_delayus()`/`std_delayms()` 直接改写 SysTick 装载值，会破坏 RT-Thread 的 1 ms 节拍（调度与喂狗都受影响）。`board.c` 用 `rt_hw_us_delay()` 覆盖了内核的 `RT_WEAK` 空实现（轮询 `SysTick->VAL` 按 HCLK 计数计时，首次调用缓存每 µs 计数；SysTick 未启动时才退回忙等），位操作类驱动（如 HT1620、GX1832）只用它；毫秒级等待一律 `rt_thread_mdelay()`。**不要改回按循环次数估算的 NOP 忙等**：每次调用的软件除法开销（约 7 µs）叠加以 ~2.3 倍偏慢的循环会把 GX1832 读时隙采样点推到下降沿后 ~37 µs（要求 15 µs 内），温度恒为无效。

### 看门狗与故障恢复

- **IWDG** 在 `rt_hw_board_init()` 中最先启动，之后无法停止，只能靠复位。由 `main()` 注册的空闲线程钩子（`rt_thread_idle_sethook`）喂狗。idle 一旦被饿死（任何线程永久阻塞），芯片约 4.1 s 后复位。调试 halt 是安全的：`iwdg_init()` 使能了 DBG 冻结。
- **HardFault**：`App/Source/interrupts.c` 强定义覆盖了 `rt_hw_hard_fault_exception()`（libcpu 中是弱定义）。它用裸 RTT 输出压栈现场，不依赖内核或 `rt_kprintf`；通过 PSP 与 MSP 的区分（`context_rvds.S` 按 `EXC_RETURN` bit2 选择）判断线程还是中断上下文，打印后死循环等 IWDG 复位。Cortex-M0+ 没有 CFSR/HFSR，只能给出压栈寄存器现场。
- **复位原因**：`main()` 快照并清除 `RCC->CSR2` 的复位标志（bit0=PVD、bit1=LOCKUP、bit3=NRST、bit4=POR、bit5=SW、bit6=IWDG）并打印。必须直接读寄存器原值：`std_rcc_get_reset_flag()` 返回 bool，拿不到完整信息。

## 参数持久化（`param.c` / `param.h`）

产品参数（P1、P2、P9～P15、P17 + 标定/零点/曲面模型）存放在 Flash 最后两页，分区表见 `Bootloader/Include/bl_layout.h`：

```
0x08000000 ~ 0x08001FFF   Bootloader + 启动记录（8 KB，见 Bootloader 一节）
0x08002000 ~ 0x0800FBFF   应用代码（uvprojx 与 eide.yml 的 IROM 均为 0x08002000 / 0xDC00）
0x0800FC00 ~ 0x0800FDFF   参数槽 A（512 B 页）
0x0800FE00 ~ 0x0800FFFF   参数槽 B（512 B 页）
```

- 每次保存写**非活动槽**，记录 = 16 B 头（magic/version/size/sequence/crc）+ 104 B 数据 = 120 B；序号递增 + CRC32（覆盖整条记录，计算时 crc 字段按 0）。写后回读比对，成功才切换活动槽；擦写中掉电则上电回退到旧槽，两槽都坏才回落默认值。当前 `PARAM_VERSION` = 10。
- **只支持当前布局**：`magic`/`version`/`size` 任一不符即视为无合法记录，回落默认值并重写。开发阶段不保留旧布局迁移路径；字段/类型变化时直接递增 `PARAM_VERSION`，已烧录设备的参数会回落默认值（需要重新标定）。
- 写前解锁目标页所在的 WRP 位（`FLASH_SINGLE_WRP_SIZE` = 8 KB 一位，1 = 不保护），写完恢复原 WRP 并重新上锁；不要改成无条件清 WRP。
- P8 是“保存全部参数”命令，**不是持久化字段**，`dps_param_t` 里没有它。
- **内部压力统一使用 kPa**（v9 起；1 kPa = 0.01 MPa 的 1/10）。`sensor_value_t.pressure`、`app_measure_t.pressure`、`zero_offset`、曲面模型的 `p_center/p_half` 与 `SENSOR_PRESSURE_MAX`（99990 = 99.99 MPa）都是 kPa。**标定页（P96/P97）暂时仍按 0.01 MPa 整数输入**，485 寄存器表也沿用 0.01 MPa，换算只发生在交界处：`app_menu.c` 的 ×10/÷10、`app_modbus.c` 的 `modbus_kpa_to_centi_mpa()`/`modbus_centi_mpa_to_kpa()`。
- **P1 是面板压力单位**（v7 新增，代码见 `param.h` 的 `PARAM_UNIT_*`）：0=MPa / 1=kPa / 2=mmH2O / 3=psi（kgf/cm²、bar、mmHg 等其余玻璃单位暂不开放）。**P2 是面板显示小数位**（v8 新增，0~2，默认 2），压力页和重量页共用。两者都只影响显示值与单位图标（`app_measure.c` 的 `app_measure_pressure_to_display()` 把 kPa 换成所选单位、按 P2 缩放），内部计算、485 实时寄存器与 RTT 日志仍固定 kPa / 0.01 MPa / 0.01 t。小数位越多，5 位数码管能表示的量程越小：mmH2O 以及设了 1~2 位的 kPa/psi 满量程会钳在 99999。
- **P14/P15 已改作 485 配置**（字段名保持 `reserved_p14/reserved_p15` 不变，不需要改布局/版本）：P14 = 从站地址 1~247，P15 = 波特率档 0=9600 / 1=19200 / 2=38400 / 3=115200（8N1 固定）。面板菜单照常可编辑（显示原始数字），非法值由 `app_modbus.c` 回落到 1 / 9600；改完在下一帧之后生效。
- 标定模型的有效性由 `sensor_cal_model_is_valid()` 判定（`cal_model_m/n` 非 0 且在合法范围），默认全 0 即无效（设备呈“未标定”）。
- `zero_offset` 是 P98 写入的零点（DIFF，单位 kPa），`sensor_read()` 在曲面模型换算后整体减去；P97/P96 标定完成时自动清零。P98 是动作命令，**不改变结构体编号**，只写这个字段。**P3 是手动零点补偿**，直接编辑这个字段：显示/编辑按 P1 单位与 P2 小数位换算（`app_measure_pressure_to_display()` / `app_measure_display_to_pressure()`），范围随单位/小数位变化（±`SENSOR_PRESSURE_MAX` 经 5 位数码管钳位）。
- `cal_model_m/n`、`cal_p_center/half`、`cal_t_center/half`、`cal_c[3][3]` 是多点/温度补偿曲面模型：`cal_model_m=0` 时模型无效，设备呈“未标定”；有效时由 P97 菜单、P96 温度补偿标定（`app_cal_commit()`）或 `sensor_cal_fit_single()`/`sensor_cal_fit_auto()` 写入，`sensor.c` 读取时关中断快照 15 个字段。P97/P96 共用同一组字段，后做的覆盖先做的。
- 字段顺序/类型变化会改变掉电存储格式，必须同时递增 `param.c` 的 `PARAM_VERSION`；记录大小必须保持 4 字节整数倍（有编译期断言）。
- `param_save()` 同步阻塞约 3–5 ms，不可在中断中调用；**现在是菜单线程与 485 线程两个写者**，`param.c` 内部有静态互斥量把落盘串行化（`param_init()` 里 `rt_mutex_init`，`param_save()`/`param_factory_reset()` 内取放），调用点不用改。
- 默认值在 `param.c` 的 `s_defaults`（说明书未给出默认值，全部为 0 并标注待确认）；**修改参数范围/步长只改 `app_menu.c` 的 `s_menu_items[]`，改默认值只改 `s_defaults`**。
- 改 IROM 起始/大小必须在 `uvprojx` 的 `<Cpu>`/`IROM`/`OCR_RVCT4` 与两份 `eide.yml` 的 `startAddr`/`mem.size` 同步，并与 `Bootloader/Include/bl_layout.h` 的自检一致；如果越过 `0x0800FC00`，链接出的代码可能覆盖参数页。

## 板级 I/O（`dps_board.h` 是引脚的唯一来源）

所有引脚宏集中在 `App/Include/dps_board.h`，与原理图网络名一一对应；驱动层只引用这里的宏，改硬件先改该文件。有效电平也是由原理图推导的，写驱动时不要按“高电平有效”的直觉改：

- 按键 KEY1~KEY3（PB8/PF1/PF2）：按下为低，外部 10k 上拉 + 100nF 消抖，内部不再开上拉
- 段码屏 HT1620（主控板网络名 `TM1622B_*`，显示板 12-07 起改为 `TM1620_*`，J1 逐脚对应）：CS#=PB3、WR#=PB4、RD#=PB5（只写不读，固定输出高）、DATA=PB6；背光 BL=PB7（高电平点亮）
- 温度 GX1832：PA3 单总线（开漏，外部 10k 上拉到 VCC_3V3）
- 压力 ADC JHM1400F：SPI1，PA4=CSB / PA5=SCK / PA6=MISO / PA7=MOSI
- RS485：PA8=DE+/RE（高=发送），UART2 TX/RX=PA9/PA10（AF2）；调试串口 J3：PA11=UART1_RX、PA12=UART1_TX（未使用）
- SWD：PA13/PA14；BOOT0：PF4；NRST：PF3

原继电器 JQ1（PA2）、光耦输入 IO_INPUT1/2（PA0/PA1）、指示灯 LED2~LED4、四位数码管 LED1、CS1237 方案（PF1/PF2）与 ST7567 图形屏（PB6~PB8 占位）都已从固件移除；PA0~PA2、PA15、PB0/PB1 新图空出。RS485 用 PA8 方向脚 + UART2（PA9/PA10），驱动与 Modbus 协议见“RS485 / Modbus RTU 从站”一节。

输出初始化约定：先写 ODR 再切输出模式，保证上电/复位瞬间不误驱动外部电路。

## 按键 / 菜单

- `bsp_key.c`：`bsp_key_scan()` 由调用方周期驱动（菜单线程 10 ms），连续 3 次采样一致才认账（约 30 ms）。提供稳定电平 `bsp_key_is_down()` 和读后清除的按下事件 `bsp_key_pressed_event()`。
- `app_menu.c`：密码页 + 参数设置页 + 标定页状态机（**3 键：SET/UP/DOWN**）；菜单经 `app_menu_view.c` → `display_screen_show()` 显示，同时保留 RTT 日志（前缀 `menu:`）。正常态短按 SET → 密码页 `P01…P99`（连续编号，UP/DOWN 逐个选择；有定义的编号为 P1、P2、P3、P9～P15、P17、P8、P98，以及 P96（温度补偿标定）、P97（拟合标定）；P4～P7、P16、P18 已删除，其余编号可选中但 SET 不执行动作）；密码页短按 SET 进入参数页或执行动作项，长按 SET 或 30 s 超时返回正常态。参数页 UP/DOWN **直接调整整个值**（短按 ±1，按住 500 ms 后每 100 ms 连发，2 s/4 s/6 s 后步进升为 10/100/1000，到 min/max 夹紧），短按 SET 写回参数并**立即 `param_save()`**，**成功后显示 `SAVED` 约 800 ms 再回密码页**，失败显示 `E-n` 约 800 ms 后回密码页；长按 SET 或 30 s 超时返回正常态。
- **P98 零点清零**：密码页选 P98 后短按 SET，采集当前压力存为 `zero_offset`（kPa）并**自动 `param_save()`**；未标定 `E-4`、采样超时 `E-3`、保存失败 `E-1`/`E-2`，结果记录后回密码页。零点不改变标定模型，只做整体平移。
- **P97 拟合标定（仅 `DPS_USING_SENSOR_FIT=1`，单温度 N=1）**：密码页选 `P97` 后短按 SET 进入；UP/DOWN 选压力点数 M（3~8），短按 SET 开始第 1 点；每点 UP/DOWN 调压力（加速规则同上）。**短按 SET 后经 `app_cal_acquire_wait()` 等待 SET 之后的新样本，最近 5 个新样本极差 ≤ 5000 计数（约 0.5 s）才记录并进入下一点；3 s 未稳定打印 `menu: fit point N sample timeout` 并停留当前点**；最后一点后调用 `sensor_cal_fit_single()`（n=1；≥3 点时先拟合 m=3，不通过再退回 m=2），通过才写曲面模型、清零 `zero_offset` 并 `param_save()`，成功后显示 `SAVED` 约 800 ms 再回密码页；拟合失败 `E-4`，旧模型不变；长按 SET 取消；**标定页不参与 30 s 超时**。P97 不经过 `app_cal` 会话；已有温度补偿模型（n>1）时照常执行，**直接覆盖为单温度模型**，不提示、不拦截。
- **P96 温度补偿标定（仅 `DPS_USING_SENSOR_FIT=1`，M 个压力点 × N 个温度点）**：`app_menu.c` 只是按键前端，网格、校验、稳定判定、拟合、落盘全在 `app_cal` 接口层。密码页选 `P96` 后短按 SET 进入（温度无效时不进入，`E-3`）；UP/DOWN 选压力点数 M（3~8，默认 5），SET；UP/DOWN 选温度点数 N（2~7，默认 3），SET 开启会话。**每个温度点**：恒温后短按 SET，非阻塞等待 GX1832 温度稳定（10 个新样本极差 ≤ 1.0 ℃，最长 30 min），自动记录温度后进入本行第 1 个压力点。**每个压力点**：第 1 个温度点用 UP/DOWN 输入压力（加速规则同上），后面各行压力固定、UP/DOWN 不起作用；短按 SET 后非阻塞等待原始码稳定并录入（口径同 P97）。全部录满后 `app_cal_fit()` 拟合（`sensor_cal_fit_auto()`，高阶优先），打印阶数、最大回代误差和全部网格点（每点一行 `cal: p,t,u`），再 `app_cal_commit()` 写模型、清零 `zero_offset` 并 `param_save()`，成功后显示 `SAVED` 约 800 ms 再回密码页。**逐点校验失败（温度次序或间距、压力递增、原始码方向或跨度）和等待超时只打 `menu: tcal ...` 日志并停留原处，按 SET 可重试，不进入 E-n 提示态**（提示态会退回密码页，丢掉已采好的温度行）；拟合失败释放会话并返回 `E-4`；长按 SET 取消（`app_cal_abort()`）并回正常运行态；**标定页不参与 30 s 超时**。温度可以升温或降温采集。
- **参数页短按 SET 立即 `param_save()` 写 Flash**；P8 保留为“保存全部”的快捷命令。参数页不再按位编辑：UP/DOWN 每次调整整个值，短按 ±1，按住 500 ms 后每 100 ms 连发，2 s/4 s/6 s 后步进升为 10/100/1000，到 min/max 夹紧。短按 SET 在正常态进密码页、在密码页进入参数/执行动作、在参数页保存并回密码页、在标定页确认当前点；长按 SET 在密码页/参数页/标定页返回或取消。
- 菜单已接入显示层：菜单状态（选中编号、当前值、标定进度）与操作结果显示在屏上，同时保留 RTT 日志（前缀 `menu:`）。屏幕 A（LCM59020）的通用字段只有 5 位，段码后端自己从页面模型生成短显示：正常页/编辑页显示主值，选号页显示 P 号，标定页带 7 段前缀（`Ft5`、`tC3`、`F 12.50`、`t26.4` / `t--`，前缀放不下时丢弃），保存成功用满刻度表示（`SAVED` 上不了 7 段），失败显示 `E-n`，另有单位图标和刻度；具体规则见“显示层”一节。屏幕 B（ST7567 点阵）后端按同一份页面模型画完整版面。
- P1、P2、P9～P15/P17 均为整数参数；范围与显示小数位集中在 `s_menu_items[]`。`decimals` 字段目前均为 0，保留给后续显示实现。**P1 是面板压力单位（0=MPa 1=kPa 2=mmH2O 3=psi），编辑页显示单位代码并同时点亮对应单位图标；P2 是面板小数位（0~2）；P3 是手动零点补偿参数（内部 kPa，选号页与编辑页按 P1 单位、P2 小数位换算显示，直接编辑 P98 使用的 zero_offset；正值使显示变小、负值使显示变大，P98 仍是自动清零动作）**。**P14/P15 已改作 485 从站地址/波特率档**（面板显示原始数字，语义见“参数持久化”与“RS485 / Modbus”两节）。
- 按键业务映射集中在 `app_menu.h` 的 `APP_MENU_KEY_*` 三个宏，原理图未标注业务名称，实物核对后只改宏。

## 显示层（`display.c` / `display_ops_t`）

显示按“页面模型 → 显示服务 → 可替换后端”分层，支持两块屏、由条件编译选择：**屏幕 A = LCM59020 段码屏（HT1620，当前硬件）**，**屏幕 B = ST7567 128×64 点阵屏（ZKYD-COG12864B-035 + u8g2，预留）**。菜单逻辑与主值显示逻辑不随屏变化，**应用/菜单只包含 `display.h`**，不直接调用某个屏的驱动：

| 文件 | 职责 | 随屏变化 |
|---|---|---|
| `app_menu.c` | 菜单状态机，只产出 `app_menu_view_info_t` | 否 |
| `app_menu_view.c/h` | 页面模型（中间层）：菜单状态 → `display_screen_t`；数值格式化、单位映射、小数位、进度换算、提示文案只在这里做一次 | 否 |
| `display.c/h` | 显示服务：统一 API、编译期选择唯一后端、ops 表 | 否 |
| `display_lcm59020.c/h` | 屏幕 A 后端：LCM59020 段表/字符/语义图标（D1~D8，通用字段 D1~D5）+ 段码排版 `lcm59020_show_screen()` | 只在本文件 |
| `display_st7567.c/h` | 屏幕 B 后端：按 `display_screen_t` 画 128×64 版面（`tools/ui_design/mockups`）；未启用 | 只在本文件 |
| `ht1620.c/h` | HT1620 控制器：CS#/WR#/RD#/DATA 位操作、32×4 显示 RAM 连续写 | 仅屏幕 A |

- **选择（`rtconfig.h` 的 `DPS_DISPLAY_PANEL`）**：`0` = LCM59020（当前），`1` = ST7567。派生出 `DPS_DISPLAY_LCM59020` / `DPS_DISPLAY_ST7567`（先 `#undef` 再定义，命令行 `-D` 覆盖无效），`display.h` 据此导出 `DISPLAY_DEFAULT_OPS`，取值非法时 `#error`。切屏只改这一个宏（EIDE 里则是用目标按钮选 `2088` / `2088_ST7567`）；新增一块屏 = 新增 `display_<panel>.c` + 在 `display.h` 加一个分支 + 登记三份工程文件。`DPS_DISPLAY_SELFTEST=1` 时 `main()` 调用通用 `display_test_pattern()`。
- **硬性规则**：`app_menu.c`、`app_menu_view.c`、`display.c` 中不得出现 `DPS_DISPLAY_*` 条件编译（`DPS_DISPLAY_SELFTEST` 除外，它只在 `main.c`），也不得包含后端私有头文件；具体屏的位数、7 段字符集、图标映射、版面坐标只允许出现在后端文件里。检查命令见“构建与烧录”的测试一节。
- **页面模型 `display_screen_t`**：屏幕无关。`kind` 选版面，`number` 是本页的 P 编号（标定页靠它区分 P97 / P96），`value` 是唯一的主值文本（已格式化，可含 `.` / `-`，也可能是 `----` / `--`），另有 `unit`、`progress`（0~1000 或 `DISPLAY_PROGRESS_NONE`）、`status_*` / `label` / `sub_label` / `meta_*` / `footer_*` 文本、`dots_*` / `cells_*` 进度、`option*`、`toast*`。点阵后端使用全部字段；段码后端按 `kind` + `number` 自己生成短显示，上层不做预排版。
- **ops 表**：`display_ops_t` 含 `init/clear/flush/show_char/set_decimal_point/set_unit/set_icon/set_scale/set_backlight` 和 `digit_count`；LCM59020 的 `digit_count=5`（通用文本字段 D1~D5，硬件 D6~D8 只走面板级接口）。未实现的函数指针可为 `RT_NULL`，`display.c` 安全跳过。
- **通用 API**：`display_show_char/text/uint()`、`display_set_unit()`、`display_set_icon()`、`display_set_scale(0~1000)`、`display_set_decimal_point()`、`display_clear/flush()`。`DISPLAY_MAX_DIGITS=8` 只是格式化缓冲上限，实际可显示位数以后端 `digit_count` 为准。
- **LCM59020 / HT1620**：玻璃为 1/4 Duty、1/3 Bias；驱动用 HT1620 四线（CS#/WR#/**RD#**/DATA，只写，RD# 固定输出高），初始化发 `BIAS 1/3 + 4 COM`（1/4 Duty）；32.768 kHz 晶振作系统时钟，内部电荷泵产生 VEE=-VDD/2（VLCD≈1.5×VDD），偏压满足玻璃 VOP=5.0V 要求。引脚为 `dps_board.h` 的 `DPS_HT1620_*`：PB3=CS/PB4=WR/PB5=RD/PB6=DATA；背光 PB7 高电平点亮（默认打开）。
- **HT1620 显存**：32 个地址（= 芯片 SEG 号）× 4 bit（COM0~COM3），写模式 `101 + 地址 0 + 32×4 bit` 一次连续写完（地址自动递增），整帧约 1.1~1.8 ms。
- **段表编号（重要）**：`LCM59020_段码排布说明.md` 里的 SEG 是 **LCD 自己的标号**，不能直接当芯片 SEG 用；映射只看原理图。显示板 **2026-12-07 修订**后的接线为：**U4 SEG0~SEG27 → U2 PIN5~PIN32（玻璃 SEG1~SEG28，全段连续）**、**U4 SEG28~SEG31 悬空**，即玻璃 SEGn 用芯片 SEG(n−1)（上一版“SEG9 悬空、SEG10 起同名直连”的问题已修正）。`display_lcm59020.c` 的 `s_digit_map`/`s_symbol_map` 已直接写成 **HT1620 SEG 号（0~27）**，`ht1620_write_all()` 从地址 0 连续写 32 个地址，不做二次换算。接线再变时按 `玻璃 SEG = 芯片 SEG + 1` 重算段表，并同步 `tools/lcd_map_check.py` 的 `to_chip()`。
- **段码表**：`s_digit_map`（D1~D8×A~G）和 `s_symbol_map`（X1~X21、S1~S34）按 `../DOC/LCM59020_段码排布说明.md` 第 6 节逐格整理；单位/图标通过 `LCM59020_SYM_*` 别名映射，D1~D4 的点位是 S15~S18；改表后跑 `python -I tools/lcd_map_check.py`（工具按文档 PIN 号比对，当前 111 个单元全部一致）。注意 D6~D8 的 A~D 段 COM 顺序与 D1~D5 相反，以真值表为准。
- **电气/硬件**：HT1620 固定 1/3 Bias + 4 COM，正好匹配玻璃的 1/4 Duty、1/3 Bias；电荷泵 VEE=-VDD/2、CC1/CC2 外接 C6、VEE 外接 C7，VLCD≈4.95V。旧 TM1622B 方案的 Duty/Bias 不匹配与 VOP 不足问题已随换型消除。SEG9 断档已随 12-07 改版消除（见上条）；两板网络名尚未统一：显示板 `TM1620_*`、主控板仍为 `TM1622B_*`（仅命名差异）。
- **段码后端的短显示**：`lcm59020_show_screen()` 按 `kind` 取内容排到 D1~D5：NORMAL / EDIT → `value`；ENUM → `option_active` 的 `0` / `1`；SELECT → `label`（`P08`）；COUNT → `Ft`（P97）/ `tC`（P96）+ 点数；POINT → `F ` / `t ` + 压力；TEMP → `t` + 温度（无效时 `t--`）。提示框：成功用满刻度表示（`SAVED` 上不了 7 段），失败显示 `toast_title`（`E-n`）。`lcm59020_show_brief()` 负责“前缀 + 文本”的适配：`.` 不占位（只有 D1~D4 有点位），前缀 + 文本放不下时先丢前缀再从尾部截断（如 P97 的 `F 12.50` 显示为 `12.50`）。状态栏/标题/页脚/进度点/网格忽略；`set_backlight` 已接 PB7（高=亮）。
- **屏幕 B（ST7567）现状**：`display_st7567.c` 已实现完整的 `display_ops_t` 和 128×64 版面绘制，u8g2 源文件、`..\u8g2` 包含路径和 EIDE 的 `2088_ST7567` Target 都已就位，**可以编译链接**（2026-12-08 实测，Keil 与 EIDE 用的是同一套 ARMCC：`-O3` 下 ROM 43804 B / RAM 5360 B，`-O1` 下 46288 / 5360，`-O0` 下 55036 / 5368，均 `0 Error(s), 0 Warning(s)`，见体积基线表）。**但没有上过板，引脚是占位值**，上板前要做的：
  1. 按 `dps_board.h`“点阵屏”一节核对 `DPS_ST7567_*`。现值沿用旧版占位分配（PB8=SPI2_SCK、PB7=SPI2_MOSI、PB6=CSB、PA15=A0、PB1=RST），只保证符合数据手册表 3-2；它与现有主控板冲突（PB8=KEY1、PB7=背光、PB6=HT1620 DATA），按这组宏编出的固件**不能烧到现有主控板上**。现有主控板的空闲脚凑不出一组完整的硬件 SPI2（MOSI 只在 PA10/PB7/PF2/PF3 的 AF0 与 PF1 的 AF2，SCK 只在 PA0/PB0/PA11/PB8），所以点阵屏必然是另一版硬件；原理图到了只改那一节，并确认点阵屏那版硬件上 KEY1 的去向。
  2. 核对 CSB 有效电平（模组说明与 ST7567 手册冲突，见 `display_st7567.c` 文件头的 `DPS_ST7567_CS_ACTIVE_HIGH`）和 u8g2 驱动变体（画面整体偏 4 列时改 `DPS_ST7567_U8G2_DRIVER`）。
  3. 实测菜单线程栈水位：`-O3`（当前配置）下最深链是拟合链 636 B（见线程栈表），按 +64 B 规则余 68 B；点阵屏显示链只有 508 B，不再是瓶颈。换优化等级会改变各函数栈帧（`-O0` 时点阵屏最深 656 B、只剩 48 B），换等级后必须重跑这一项；若实测水位偏高，把 `MENU_THREAD_STACK_SIZE` 提到 832（`-O3` 下 RAM 还剩 784 B）。


## 测量处理（`app_measure.c`）

测量线程的处理链：`sensor_read()` → `app_measure_update()`。模块**不建线程**、不访问总线。

- `app_measure.c`：P17 一阶低通（Q16 定点，`tau = P17 × 20 ms`，`Ts = APP_MEASURE_PERIOD_MS = 100 ms`，P17=0 直通）、P9 选择压力/重量、P1/P2 显示换算。内部压力是 kPa；重量公式 `m_kg = P(kPa) × D² × n / 12490`、`W_kg = m_kg × P12/1000 − P13`，显示 `W_kg/10`（0.01 t）；12490 由 π/4 ÷ 9.80665 按 kPa→kg 推得，误差 < 0.5%。P9=0 时 `value` 用 `app_measure_pressure_to_display()` 把 kPa 换成 P1 单位、按 P2 缩放小数位（压力与重量页共用，0~2 位），超过 99999 钳位；`pressure` 始终是 kPa，日志与 485 在各自模块换算成 0.01 MPa。
- 存储单位：P12 为千分比倍率（1000=1.0），P13 为 kg。
- 换算口径是工程约定（说明书 Q-01～Q-14 未定义），改换算只动 `app_measure.c`。

**报警（E.1～E.5）与指示灯已整体删除**：`app_alarm.c/h`、`bsp_gpio.c/h`、P5～P7/P16 参数、菜单中的报警相关项都不再存在；测量线程只刷新测量快照供日志服务读取。

## 传感器抽象层（`sensor.c` / `sensor_jhm1400.c`）

- 压力 ADC 后端固定为 JHM1400F（`rtconfig.h` 的 `DPS_SENSOR_JHM1400F=1`、原始值模式；`sensor.h` 对其它取值有 `#error`）。`SENSOR_DEFAULT_OPS` 指向 `sensor_jhm1400_ops`；CS1237 后端已随新硬件移除。
- `sensor_ops_t` 把具体 ADC 与业务隔开；`sensor_init(SENSOR_DEFAULT_OPS)` 绑定后端并初始化芯片，`sensor_read()` 返回原始值/压力（kPa）/`calibrated`/`saturated`。`sensor_ops_t.name` 用于启动日志（`sensor: jhm1400f ready`）。
- **单读者约定**：只有测量线程访问压力 ADC 总线。P97/P96 标定只读 `sensor_get_last_raw()` 维护的最近原始值快照（1 s 内有效），不要从菜单线程或其它线程直接调用 `jhm1400_*`，否则会与测量线程争用总线。
- 压力换算走曲面模型：模型有效时调用 `sensor_cal_eval()` 反解压力；模型无效或反解失败时读数无效（`calibrated=false`，显示 `----`）。`saturated` 表示超出标定范围或温度降级，供日志观察。
- 换算结果再减去 `param->zero_offset`（P98 零点）后返回；`sensor_raw_to_pressure()` 本身不减零点，P98 采集用的就是未平移的值。
- 标定数据存在 `dps_param_t` 末尾，sensor 层不拥有存储；菜单是唯一写者，sensor 读取时关中断快照 6 个字段。
- `DPS_USING_SENSOR_FIT` 固定为 1，压力换算只走曲面模型。**n>1 且温度失效时**用 `t_center` 代入（t̂=0），读数失去温补但保持有效，`saturated` 置位标出降级；模型无效或反解失败则读数无效。`sensor_calibration_valid()` 即“模型有效”，不要求温度有效。
- 温度接口：`sensor_set_temperature(t_01c, valid)` / `sensor_get_temperature()`，单位 0.1 ℃；超过 `SENSOR_TEMP_STALE_MS`（5 s）未更新视为无效。温度源为 `sensor_temp.c` 的 GX1832 采集（见下节），测量线程每 100 ms 推进状态机、约每秒更新一次；传感器无应答或读数无效时接口返回 false。`sensor_get_temperature_with_tick()` 额外返回更新节拍，供 `app_cal` 判别新样本。

## 温度采集 GX1832（`sensor_temp.c` / `sensor_temp.h` / `gx1832.c`）

- **硬件**：U6 GX1832（CT1820/GX1832G）的 DIO 接 PA3，单根开漏总线，R23 10k 上拉到 VCC_3.3V（主控板 17:12 修订后）。引脚在 `dps_board.h` 的“温度采集 GX1832”一节。**2026-12-16 实测：该板 PA3 配 NOPULL 时恒为低（R23 外部上拉未生效，焊接/料号待核），开内部上拉后总线空闲为高、器件正常应答；`gx1832_init()` 已启用 GPIO_PULLUP（外部 10k 若在位并联无碍）。**
- **协议**：DS18B20 兼容，SKIP ROM(0xCC) + CONVERT T(0x44) / READ SCRATCHPAD(0xBE)；12 位分辨率 0.0625 °C，转换最长 750 ms。`gx1832.c` 负责位时序（PA3 开漏，`rt_hw_us_delay`，单字节/复位脉冲期间关中断）。**2026-12-16 实测该板 GX1832 只返回前 5 字节有效（如 `50 05 55 00 7F`，0x0550=上电默认 85 °C，转换后 `5D 01`/`5E 01`≈21.8~21.9 °C），第 6~9 字节读回 0xFF、无可用 CRC，故 `GX1832_VERIFY_CRC` 默认 0，只读温度所需的 2 字节再做全 0/全 FF 与范围检查。**
- **非阻塞状态机**：测量线程每 100 ms 调 `sensor_temp_update()`。没有转换在进行时先 `gx1832_start_convert()`；距发起 ≥ `GX1832_CONV_MS`（800 ms）后读回。成功做 0.1 °C 一阶 IIR（旧 3/4 + 新 1/4）并 `sensor_set_temperature()`；失败（无应答/CRC/超范围 −55~125 °C）立即置无效并清滤波。
- **日志**：`app_log.c` 的周期行末尾 `T=<温度>`（0.1 °C），无效时 `T=--`。
- **资料**：参考实现见 `../../MiGan/参考/OCFM_V2-main/Drivers/CT1820/`（CT1820 = GX1832G）；本工程 `DOC/` 未附 GX1832 规格书。

## 标定接口层（`app_cal.c` / `app_cal.h`）

把“什么数据算合格、怎么拟合、怎么落盘”集中在这一层，前端只负责取数和交互。**新增标定入口（按键、485、其它通信）时接这一层，不要把校验和拟合逻辑写进前端。**

- **分工**：按键菜单 `app_menu.c`（P96）是第一个前端，485 上位机标定（`app_modbus.c` 标定寄存器）是第二个前端，两者调用同一组 `app_cal_*()`。本模块不建线程、不处理按键、不打印日志，前端根据返回码自己决定怎么提示。调用示例见 `app_cal.h` 文件头。
- **会话**：`app_cal_begin(owner, m, n)` 开启，同一时间只有一个前端能标定（`APP_CAL_ERR_BUSY`）；会话由 `owner`（`APP_CAL_OWNER_MENU` / `APP_CAL_OWNER_HOST`，新前端加自己的枚举值）独占，其它前端调用录入/收尾函数返回 `APP_CAL_ERR_STATE`。结束只有两条路径：`app_cal_commit()` 或 `app_cal_abort()`。**没有提交就离开的前端必须 `abort`**，否则会话一直占着，下一次 `begin` 只会返回 `ERR_BUSY`。
- **录入**（前端给数据）：`app_cal_set_pressure()`、`app_cal_set_temperature()`、`app_cal_capture(owner, pi, ti, raw)`。校验不通过时不录入、返回 `APP_CAL_ERR_DATA`，原因用 `app_cal_last_fail()` 读（`app_cal_fail_t`）。规则：
  - 温度点按下标递增录入，不能跳过或改写；与上一点间距 ≥ 5.0 ℃；第 3 点起差值方向与第 1、2 点相同（升温、降温采集都可）。
  - 已录入的相邻压力点严格递增，且都已设定压力值。
  - 所有温度行内相邻的已录入原始码方向一致（升、降都可，由第一对录入的点决定），跨度 ≥ `SENSOR_CAL_MIN_SPAN`。
- **设备自采**（非阻塞步进，前端在自己的周期循环里推进）：`app_cal_temp_capture_start/poll(owner, ti)` 等 GX1832 温度稳定后录入温度；`app_cal_point_capture_start/poll(owner, pi, ti)` 等原始码稳定后录入压力点（采样前先查压力是否递增）；`app_cal_acquire_start/poll()` 只取一个稳定值、不入网格，`app_cal_acquire_wait()` 是它的阻塞封装（P97 的取样用它）。稳定口径：原始码 5 个新样本极差 ≤ 5000 计数、超时 3 s；温度 10 个新样本极差 ≤ 1.0 ℃、超时 30 min。“新样本”只认采集开始之后更新的样本。采集步进是单实例，再启动返回 `APP_CAL_ERR_BUSY`。
- **收尾**：`app_cal_fit()` 只拟合不改参数（先整理温度行顺序，再 `sensor_cal_fit_auto()`），前端可以先看结果；`app_cal_commit(owner, &model)` 写模型、清零 P98 零点、`param_save()` 并结束会话（落盘失败也结束：RAM 中已是新模型，与 P97 一致）。
- **并发约定**：除 `app_cal_acquire_wait()` 外都不阻塞，可在任意线程调用；`app_cal_fit()`（25~100 ms）和 `app_cal_commit()`（Flash 写 3~5 ms）必须在线程上下文。`param_save()` 目前是菜单线程单写者，出现第二个写参数的线程后要给 `app_cal_commit()` 加互斥量（标定落盘只走这一个入口）。P97 不经过会话，两个前端同时标定只靠采集步进的 `ERR_BUSY` 兜底——接 485 时建议把 P97 也迁到会话上（N=1）。
- **资源**：静态会话体约 390 B（`sensor_cal_grid_t` 296 B + 稳定窗口 40 B）。`DPS_USING_SENSOR_FIT=0` 时整个模块编译为空。
- **自检**：`DPS_USING_CAL_SELFTEST=1` 时 `app_cal_selftest()` 按上位机前端的用法走一遍接口（显式给温度和原始码：会话锁与所有者、温度间距/次序、未录满不能拟合、原始码方向/跨度、压力递增、降序温度行整理、拟合反解、放弃），不提交、不写 Flash，输出 `cal api: PASS/FAIL`。

## 多点/温度补偿标定（`sensor_cal.c`）

- **位置**：整套算法在 `App/Source/sensor_cal.c` + `App/Include/sensor_cal.h`，不依赖 RT-Thread、不访问总线、不读写 Flash；`sensor.c` 只做编译期选择、参数快照和 P98 零点。
- **开关**：`rtconfig.h` 的 `DPS_USING_SENSOR_FIT` 固定为 1（曲面模型 + P97 单温度多点拟合 + P96 温度补偿标定）；0 会触发 `sensor.h` 的 `#error`。`DPS_USING_CAL_SELFTEST=1` 时启动跑合成数据自检（`sensor_cal_selftest()` 和 `app_cal_selftest()`），要求同时 `DPS_USING_LOG=0`（自检用的 896 B main 栈与自检网格仍按最保守配置保留，`sensor_cal.c` 有 `#error` 保护）。
- **模型**：`u = ΣΣ c[a][b]·p̂^a·t̂^b`，p、t 归一化到 [-1,1]；m=2~3、n=1~3。第一阶段逐温度拟合 u(p)，第二阶段逐系数拟合 k_a(t)；运行期只做 `k_a(t)` + 牛顿反解，不再拟合。
- **校验**：点数/网格/单调坐标/正规方程主元/`du/dp` 同号/回代误差 ≤ 0.5% 量程（`SENSOR_CAL_MAX_ERROR_PERMILLE`），任一失败不覆盖旧模型。
- **耗时实测**（48 MHz 软浮点，5×4 网格）：单次 3×3 拟合含校验约 3～5 ms；`sensor_cal_fit_auto()` 四组阶次约 37～38 ms；`sensor_cal_fit_single()`（P97 用）同量级。8×7 网格按样本数推算约 10 ms / 100 ms。运行期反解约 30～80 µs。自检构建打印 `cal bench: fit33 x5=... ms, auto=... ms` 和 `cal single: ...`。
- **标定入口**：FIT=1 时有两个。P97 菜单做单温度多点标定（`sensor_cal_fit_single()` → `sensor_cal_model_store()` → `param_save()`，不经过 `app_cal`）；M×N 温度补偿标定走 `app_cal` 接口层（见上一节），按键前端是 P96 菜单，485 前端是 `app_modbus.c` 的标定寄存器块。P96 与 P97 共用模型字段，后做的覆盖先做的。
- **延迟拟合**：`app_cal_fit_request()` / `app_cal_service()` / `app_cal_fit_result()` 是给 485 线程用的三件套——拟合请求只是置标志，真正执行在菜单线程（`app_cal_service()`，每 10 ms 调一次），因为 `sensor_cal_fit_auto()` 的调用链约 500~604 B，放不进 485 线程的 448 B 栈。P96 仍直接调 `app_cal_fit()`。
- **P97 阶次选择**：`sensor_cal_fit_single()` 从高到低试，≥3 点时先拟合 m=3，通过校验即采用，不通过再退回 m=2（只有 2 点时只能取直线）。不取“第一个达标的低阶”：LS 直线把抛物线残差平分（两端 +NL/2、中点 −NL/2），非线性 ≤ 约 1% 量程时直线也能通过 0.5% 校验，中段会留下最大 0.5% 量程的残差。`sensor_cal_fit_auto()`（M×N，由 `app_cal_fit()` 调用）同样高阶优先：按 (3,3)→(3,2)→(2,3)→(2,2) 尝试（受点数约束；有 2 个以上温度点时不考虑 n=1），取第一个达标模型；全部候选都没过单调性检查时最大误差输出 -1。`tools/cal_surface_ref.py` 的 `fit_auto()` 顺序与固件一致。
- **网格**：`sensor_cal_grid_reset()` 的压力/温度数组可为 NULL（先建空网格，随后逐点写入，`app_cal` 用这种方式）；`sensor_cal_grid_sort_temperature()` 在温度点按降温次序采集时翻转行序（幂等），`sensor_cal_fit()` 本身要求 `t[]` 严格递增。
- **温度越界**：`sensor_cal_eval()` 在 n>1 且 |t̂|>1 时把 t̂ 限幅到端点——按最近端点温度的曲线换算，不沿温度多项式外推（二次项在范围外容易发散），并置 `extrapolated`。
- **菜单栈**：P97/P96 的拟合都在菜单线程执行。FIT=1 时 `MENU_THREAD_STACK_SIZE=768`（FIT=0 为 512，容纳 `app_menu_view → display_screen_show` 绘制链）；callgraph 实测最深 604 B（P96 收尾链 `menu_tcal_finish → app_cal_fit → sensor_cal_fit_auto → …`），加 64 B 后余 100 B。接入菜单显示后需重新跑 callgraph 复核绘制链深度。
- **温度源**：`sensor_temp.c` 的 GX1832 采集（PA3 单总线）。引脚在 `dps_board.h` 的“温度采集 GX1832”一节；接入后曲面模型 `n>1` 才有有效温度输入。
- **验证**：`python tools/cal_surface_ref.py --synthetic`（PC 参考）；`--csv` 可读实测数据，也可直接读板端 P96 结束时打印的 `cal: p,t,u` 行；板端自检输出 `cal selftest: PASS ...`、`cal single: PASS ...`、`cal temp grid: PASS ...`、`cal api: PASS ...`。

## 压力采集 JHM1400F（`jhm1400.c` / `sensor_jhm1400.c`）

JHM1400F 是 24 位桥式传感器信号调理 ADC，SDK 例程就是硬件 SPI；本工程使用 **CIU32F032 硬件 SPI1**，具体引脚尚未确定，集中在 `dps_board.h` 的“压力 ADC 方案二”一节（当前为 SPI1 默认引脚占位），命令顺序、状态轮询和数据解析照 SDK `Src/jhm.c`：

- 引脚：CSB / SCK / MISO(SDO) / MOSI(SDI) 四根线，端口/引脚宏在 `dps_board.h`，硬件确认后只改该节。SPI 模式需与芯片 OTP 的 CPOL/CPHA 一致（默认 0/0，驱动按模式 0）；INT 不使用，驱动轮询 status 的 BUSY 位。
- SPI：主机、8 bit、MSB first、48 MHz/128 = 375 kHz（手册上限 10 MHz）。CSB 由软件控制，SPI 内部 NSS 置高；SPI1 时钟走 APB2（`std_rcc_apb2_clk_enable`）。
- 命令帧固定 3 字节（命令 + 数据高/低；0xA8/0xAD/0xAE 的数据字节填 0），命令执行后用 NOP(0xFA) 读回：首字节 status，之后按命令返回数据。SDK `SSC_Transmit/Receive` 对应 `jhm1400_spi_write_cmd()` / `jhm1400_spi_read_frame()`。
- 初始化流程（对应 SDK `JHM_press_temp_original()`）：`0xA8` 切 NOR 并轮询到 `(status & 0x60)==0 && !BUSY`（CYC 最慢 1024 ms，超时 2 s）→ `0xAC` 写 OSR（Data0=`OSR_T<<4|OSR_P`，Data1=0，同时触发一次 B+T 测量）→ `0xEB/0xEC` 写 AFE_CFG1/2 → 丢弃首帧。校准模式（`DPS_JHM1400_USE_CAL=1`，对应 SDK `JHM_read_calibration()`）先 `0xEE` 写 0x0800 置 CAL_EN。
- 读数：原始模式 `0xAD` 读 4 字节，24 位补码符号扩展（SDK 的解析没有符号扩展，本驱动修正）；校准模式 `0xAC` 读 6 字节，取 20 位电桥左移 4 位交给 `sensor.c`，温度字段丢弃。温度仍用 GX1832：数据手册 4.3.1 明确 JHM 内部温度未校准，不能作绝对温度。
- OSR=128×（`JHM1400_OSR_P/T=0`）单次电桥转换 69.6 ms，100 ms 采样周期内完成；校准模式每次还要测温度，约 139 ms/次。`SENSOR_READY_TIMEOUT_MS` 500 ms 足够。
- AFE 配置默认按 SDK 例程写 0x261A/0x0840（SDK 注明是示例值，上板前必须按实际传感器复核）；`JHM1400_AFE_CFG_WRITE=0` 则完全用 OTP 工厂值。校准模式必须关闭 AFE 写入（`#error` 保护），否则 OTP 校准系数失效。
- 等待用 `rt_thread_mdelay(1)` + `rt_tick_get()` 截止时间；SPI 单字节收发是硬件决定的有界短等待。`jhm1400_init()` 末尾按 `JHM1400_PREHEAT_SAMPLES` 丢弃首帧。status=0xFF 视为 MISO 浮空/器件无响应，直接返回通信错误。
- 不做额外滑窗滤波：OSR=128 噪声很小，`app_measure` 的 P17 低通与 `app_cal` 的 5 样本稳定判定已覆盖。
- 器件资料：`../DOC/JHM1400F_SDK/JHM1400F_Datasheet.md`、`JHM1400F_例程使用说明.md` 与两个硬件 SPI 例程。

## 控制台 / RTT 门控

`App/Include/rtconfig.h` 中的 `DPS_USING_RTT` 是唯一开关：

- `0` —— RTT 整体编译剔除；`rt_kprintf` 格式化后丢弃；镜像最小。
- `1` —— 系统日志、调试输出、HardFault 现场全部走 **RTT 通道 0**，用 J-Link RTT Viewer 或同类工具读取。需要接 J-Link。**当前 rtconfig.h 配置为 1**。

应用代码必须包含 `App/Include/dps_rtt.h`（它按相对路径引入 `SEGGER_RTT.h`，因而在 MDK 和 EIDE 下都不依赖 include path 配置）。**不要**直接 `#include "SEGGER_RTT.h"`。

RTT 缓冲在 `segger-rtt/Config/SEGGER_RTT_Conf.h`：上行 256→**128**、下行 64→**16**（6 KB SRAM 裁剪）。单次 `rt_kprintf` 最长 `RT_CONSOLEBUF_SIZE-1 = 95` 字符，128 仍能整行写入（RTT 是 `NO_BLOCK_SKIP`，大于剩余空间的整次写入会被整段丢弃，所以上行不能再降到 64）；主机长时间不读时 SEGGER RTT 会整段丢弃而不是截断半行。下行只用来收 `log on/off`（≤15 字符，16 B 足够）。

## 日志服务（`app_log.c`）

日志服务只负责**周期性状态快照**，不接管事件日志：菜单操作（`app_menu.c`）仍直接 `rt_kprintf`。**不单独建线程**：菜单线程每轮（10 ms）调用 `app_log_service()`，服务内部按 `rt_tick_get()` 每 `APP_LOG_PERIOD_MS`（当前 500 ms，2 Hz；用于观察原始码）打印一行（典型 ≤ 70 字符；`RT_CONSOLEBUF_SIZE`=96，极端大数值可能被截断）：

```
L <秒>s P=<压力> W=<重量> r=<原始值> c=<标定有效> s=<饱和> T=<温度>
```

采样无效时 `P=---- W=---- c=0`。`P` 是滤波后压力，`W` 始终按 P10～P13 换算（与 P9 无关）；`r` 是 JHM1400F 的原始码（完整 24 位）；`T` 是 GX1832 温度（0.1 °C，如 `25.3`/`-5.0`，无效时 `--`）。数据经 `app_measure_snapshot()` 和 `sensor_get_temperature()` 快照，日志服务不访问 SPI1/单总线。

**两层开关**：

| 开关 | 位置 | 行为 |
|---|---|---|
| `DPS_USING_LOG` | `rtconfig.h` | 0 = 整个模块条件编译剔除（静态缓冲、命令解析、状态行都不编译），`app_log_*` 退化为空实现；1（当前配置）= 编译进镜像 |
| `DPS_USING_RTT` | `rtconfig.h` | 必须同时为 1 才真正轮询/打印（没有控制台就没有日志）；为 0 时模块编译为空，菜单中的调用点也被 `#if` 剔除 |
| 运行期 | `app_log_set_enabled()` 或 RTT 下行命令 | `log on` / `log off`，关闭后服务仍在菜单线程里持续轮询命令 |

- 关闭时服务**不退出**（它本来就没有自己的线程）：只跳过状态行，保留命令轮询，否则再也收不到 `log on`。轮询是一次 `SEGGER_RTT_HasKey()`，开销可忽略。
- 命令按行解析（`\r`/`\n` 结束），最长 15 字符；`log` 或 `help` 打印当前状态与可用命令。
- 资源：不占线程栈/TCB；只有 16 B 命令缓冲 + 4 B 节拍 + 开关变量。状态行链最深 332 B（`app_log_report → rt_snprintf`），小于菜单线程现有 604 B 调用链，菜单栈不需要加大。合入前日志线程的 448 B 栈 + 120 B TCB 已省掉（约 568 B）。
- 已验证的宏组合：`(RTT,LOG)` = (1,1) 默认、`(1,0)`、`(0,1)` 均可编译；`FIT=0 + RS485=0` 组合也验证过。

## RS485 / Modbus RTU 从站（`bsp_rs485.c` / `app_modbus.c`）

- **物理层**：UART2（PA9=TX / PA10=RX，AF2，APB1，PCLK 48 MHz），PA8 控制 U5 的 DE 与 /RE（高=发送）。两个模块分工明确：`bsp_rs485.c` 只搬字节 + 管方向，`app_modbus.c` 判帧、CRC、功能码、寄存器表、参数落盘与 485 标定前端。
- **接收**：`UART2_IRQHandler`（`interrupts.c`）→ `bsp_rs485_rx_isr()`：读 DR 压入 64 B 环形缓冲、记录 `rt_tick_get()`、清 ORE/FE/NOISE/PE 并计数。**ISR 不调用任何 RT-Thread API**（没有信号量、没有 `rt_interrupt_enter`），线程自己 1~5 ms 轮询。
- **判帧**：485 线程看到缓冲里有字节后，等“最后一个字节后静默 ≥3.5 字符”再取帧：9600→5 ms、19200→3 ms、38400→2 ms、115200→1 ms（`s_gap_ticks`）。帧长上限 64 B，超长/溢出只丢帧并限流打日志。
- **发送**：`bsp_rs485_send()`：清 TC → 先清接收环 → DE 高 → 逐字节等 TXE → 全部写完**等 TC** → DE 拉低。不能等 TXE 就拉低，否则最后一个字节被截断。发送阻塞约等于帧传输时间（9600 下 10 字节约 10 ms），只在 485 线程里调用。
- **协议**（沿用 MiGan 从站的做法）：FC03/04 读、FC06 写单个、FC16 写多个；坏 CRC 与地址不符静默丢弃；广播只写不应答；读未映射填 0、写未映射异常 02、数量/值越界异常 03、设备侧失败（未标定/采样过期/落盘失败/标定忙）异常 04；每次写请求成功后 `param_save()`（FC16 一帧一次）。
- **寄存器表是草案 v0**：地址/语义集中在 `app_modbus.c` 的 `s_regs[]`，文档在 `../DOC/Modbus寄存器表_2088_草案.md`（正式协议到了只改表 + 文档，引擎不动）。该文档 3.5/3.6 的 4G/报警节在当前固件中没有对应实现（P4/P7/P8/P11/P31/P32 不在参数结构体里），3.2 中“0x0003、0x0010~0x0014 未映射”也已过时——一律以 `s_regs[]` 为准。表里含实时值（压力/重量/原始码/温度/模型）、P1/P2/P9~P15/P17/P98、动作命令（零点清零、恢复出厂、进 Bootloader，确认值 0x5AA5）、485 标定块 0x0200~0x0209。P1/P2 在 0x001A/0x001B（只影响面板显示，0x0002 实时压力仍固定 0.01 MPa）。**协议单位保持 0.01 MPa，固件内部是 kPa：** 0x0002 压力、0x0019 零点（`MB_SRC_ZERO_OFFSET`）、0x0209 标定压力都在读写边界用 `modbus_kpa_to_centi_mpa()` / `modbus_centi_mpa_to_kpa()` 换算（×10 / ÷10，四舍五入），寄存器表本身与上位机文档不需要改口径。
- **从站地址/波特率复用 P14/P15**：P14=地址 1~247，P15=波特率档 0=9600 / 1=19200 / 2=38400 / 3=115200，8N1 固定。非法值回落 1 / 9600。写 P14/P15 的应答**先用旧配置发完**，下一轮循环再由 `modbus_sync_config()` 切换（换波特率时主站要自行换挡）。
- **并发**：`param_save()` 现在由菜单线程与 485 线程共用，`param.c` 内部有一个静态互斥量（`param_init()` 建立）；多字段写用 `rt_enter_critical()`/`rt_hw_interrupt_disable()` 包住，避免读到半套参数。
- **485 标定前端（设备自采）**：用 `APP_CAL_OWNER_HOST`。写 0x0200 开/关会话，0x0209 设压力点，0x0203=10/11 启温度点/压力点采集（设备自己等稳定后录入），0x0203=12 拟合、=13 提交；进度读 0x0206~0x0208。**拟合不在 485 线程执行**：`app_cal_fit_request()` 置请求，菜单线程每轮调 `app_cal_service()` 跑 `app_cal_fit()`（深度约 500 B，485 线程栈放不下），485 线程轮询 `app_cal_fit_result()`；提交（`app_cal_commit()`，含落盘）在 485 线程完成。会话互斥：面板 P96 占着时 485 的 `app_cal_begin()` 返回 `ERR_BUSY`（异常 04）。
- **零点清零**用 `sensor_get_last_pressure()`（测量线程维护的“未减零点压力”快照），485 线程不跑 `sensor_raw_to_pressure()` 的浮点链；`app_measure` 也缓存了与 P9 无关的重量（`app_measure_last_weight()`），供日志与 485 读取。
- **开关/自检**：`rtconfig.h` 的 `DPS_USING_RS485`（默认 1；为 0 时模块编译为空、不建线程，但仍要求 `DPS_USING_SENSOR_FIT=1`，否则 `app_modbus.c` 用 `#error` 拦截）。`DPS_MODBUS_SELFTEST=1` 时启动向 `app_modbus_handle()` 灌合成帧（读版本、未映射填 0、越界写、广播、FC16 整段拒绝、坏 CRC、地址不符、标定 begin/abort/未录满拟合），输出 `modbus selftest: PASS/FAIL`。
- **PC 工具**：`python tools/modbus_test.py --port COMx [--scan|--cal|--bootloader]`，另有 `--crc "01 03 00 00 00 01"` 补 CRC。`--bootloader` 写 0x0022=0x5AA5，应用应答后软复位进 Bootloader 升级模式。

## 源码布局与职责

- `App/Source/` —— `main.c`（入口、复位原因、初始化顺序、测量线程）、`board.c`（RT-Thread 板级移植：SysTick、`rt_hw_board_init`、`rt_hw_us_delay`、控制台输出）、`common.c`（系统时钟、IWDG）、`interrupts.c`（NMI/SVC、`UART2_IRQHandler`、强定义的 HardFault）、`bsp_key.c`（KEY1~KEY3 消抖）、`bsp_rs485.c`（RS485：UART2 初始化/波特率、DE 方向时序、接收环形缓冲与 ISR、半双工发送）、`app_modbus.c`（Modbus RTU 从站：CRC、功能码、寄存器表、485 线程、485 标定前端）、`ht1620.c`（HT1620 四线位操作与显示 RAM 写入）、`display.c`（显示服务/ops 分发）、`display_lcm59020.c`（屏幕 A 段码后端：段表 + 段码排版，D1~D8/通用 D1~D5）、`display_st7567.c`（屏幕 B 点阵后端，已登记、未启用）、`gx1832.c`（GX1832 单总线时序/CRC）、`jhm1400.c`（JHM1400F 硬件 SPI1：命令帧、状态轮询、0xAD/0xAC 读数）、`sensor.c`（传感器抽象层、曲面模型换算、零点减法、最近原始值/未减零点压力快照）、`sensor_jhm1400.c`（JHM1400F 后端适配）、`sensor_temp.c`（GX1832 非阻塞采集与 IIR）、`sensor_cal.c`（多点/温度补偿：两阶段最小二乘、在线牛顿反解、单调性/精度校验、合成数据自检）、`app_cal.c`（标定接口层 + 延迟拟合三件套）、`param.c`（参数默认值、Flash 持久化、落盘互斥量）、`app_menu.c`（参数菜单线程）、`app_menu_view.c`（页面模型：菜单状态 → 屏幕无关的 `display_screen_t`）、`app_measure.c`（P17 滤波与 P9 压力/重量换算、重量快照）、`app_log.c`（日志服务与编译期/运行期开关，运行在菜单线程）。`tm1622b.c`、`cs1237.c`、`sensor_cs1237.c` 仍在磁盘但不登记到工程；`display_st7567.c` 已登记，仅在 `DPS_DISPLAY_PANEL=1` 时参与编译。
- `App/Include/` —— `rtconfig.h`（内核配置与项目功能开关）、`dps_board.h`（引脚唯一来源）、`display.h`（显示服务/ops 表/页面模型 `display_screen_t`）、`display_lcm59020.h`、`display_st7567.h`、`ht1620.h`、`gx1832.h`、`bsp_key.h`、`bsp_rs485.h`、`app_modbus.h`、`dps_rtt.h`、`common.h`、`main.h`、`interrupts.h`、`sensor.h`、`sensor_temp.h`、`sensor_cal.h`、`app_cal.h`、各业务头文件
- `Drivers/` —— 厂商 STD 库（16 个 `std_*.c` 加 `std.c`，共 17 个源文件全部编入，链接器丢弃未引用函数）与 CMSIS；是 `../CIU32F032_STDLib_V1.0.1/Drivers/` 的副本，升级时从上游同步并保持两套工程登记一致
- `rtthread-nano/` —— RT-Thread Nano 源码子集；**只有两套工程文件里列出的文件会被编译**（不是整棵树）
- `segger-rtt/` —— SEGGER RTT v6.73b
- `eide/` —— 仓库跟踪的 EIDE 工程、随仓库携带的器件包（`.pack/`、`.cmsis/`）、VS Code 工作区与任务；`App/MDK/` 下另有一份同构的 EIDE 工程（`App/MDK/.eide/eide.yml`，已随仓库跟踪，产物 `App/MDK/build/`，见“构建与烧录”）
- `tools/` —— PC 端参考/校验脚本：`cal_surface_ref.py`（曲面标定合成数据自检 / CSV 拟合，可读板端 `cal: p,t,u` 行）、`lcd_map_check.py`（`display_lcm59020.c` 段码表与排布说明逐格比对）、`modbus_test.py`（485 冒烟测试 / 地址波特率扫描 / 485 标定流程 / 补 CRC）、`ui_design/`（屏幕 B 的 128×64 版面 mockup 与生成脚本 `render_mockups.py`，需 Pillow）；不参与固件构建
- `App/MDK/startup.s` —— 两套构建系统共用；`Stack_Size = 0x200`（512 B，MSP，仅供中断/异常使用），`Heap_Size = 0`

## 扩展固件时的约定

- **外设资料**：任何外设实现前，先按上文查数据手册、用户手册和 SDK 示例；不要凭记忆写寄存器，也不要照搬其它 MCU 的代码。
- **新外设**：板级引脚加到 `dps_board.h`；初始化写 `xxx_init()`（通用外设在 `common.c`，板级在 `bsp_xxx.c`），在 `main()` 里按依赖顺序调用；NVIC 优先级与使能放在 `main()` 中、开中断之前。
- **中断服务程序**：在 `interrupts.c` 实现，在 `interrupts.h` 声明。
- **绝不定义** `PendSV_Handler`、`SysTick_Handler`、`HardFault_Handler` —— 它们分别由 `rtthread-nano/.../context_rvds.S` 与 `App/Source/board.c` 提供，重复定义是链接错误。
- **不要关闭** `RT_USING_LIBC`（armcc 下 `rtthread.h` 的 `va_list` 依赖它）和 `RT_USING_IDLE_HOOK`（`rt_thread_idle_sethook` 的声明来源，喂狗依赖它）。
- **IPC 只启用互斥量**（`RT_USING_MUTEX`；信号量/事件/邮箱/消息队列都已关闭，`_object_container` 3 项共 48 B）。`rtthread-nano/rt-thread/src/ipc.c` **已登记**在两套工程文件里，不要再加第二次。以后启用新类型时打开 `rtconfig.h` 里对应的 `RT_USING_*` 宏（注意 `cs1237.c` 用到信号量，它目前不参与编译）。无堆模式下只能用静态对象（`rt_mutex_init` 等），`*_create`/`*_delete` 不可用。
- **体积优化优先级**：优先删业务层的冗余（旧布局兼容、重复路径、重复表），不要靠覆盖内核 `rt_vsnprintf`/`print_number` 来省 Flash；2026-12-07 的 4.2 KB 精简（ROM 49344→45080）即按此原则完成。优化等级三处（Keil `<Optim>`、两份 EIDE 工程）统一固定为 `-O3`，改它要同时改三处并重测体积与线程栈。
- **代码风格**：`.clang-format` 位于 `eide/`（`App/MDK/` 下有相同副本）—— Microsoft 基础风格，4 空格缩进，不用 Tab，不限列宽，Linux 大括号风格，case 标签缩进，连续赋值对齐。沿用现有的分节注释风格（`/*---- includes ----*/`、Doxygen `@brief/@param/@retval/@note` 文件头）。如本机装有 clang-format，可执行 `clang-format --style=file:eide/.clang-format -i App/Source/*.c App/Include/*.h`（未纳入构建流程）。

## 硬件 / 调试备注

- 调试器为 J-Link，在 `2088.uvoptx` 中选中 `Segger\JL2CM3.dll`；该文件带有探针序列号（`-U<serial>`）。换探针时在 Keil 的 Options → Debug → Settings 里重新选一次。
- J-Link Commander 的 `connect`/`loadfile` 会复位目标且常常留下 halt；此后如果 RS485/串口无输出，先执行 `r` 再 `g`。
- Keil 下载只擦除被编程的扇区，参数页会保留；要清参数需整片擦除。
- 原理图核查项（2026-12-07 新图）：① 主控板 U6/R23/C15 的供电已按 17:12 修订并入 `VCC_3.3V`（原 `VCC_3V3` 悬空问题关闭）；② 显示板 SEG 接线已按 12-07 修订改为芯片 SEG0~27 连续驱动玻璃 SEG1~28（SEG9 断档消除），软件段表已同步（见“显示层”一节）；两板网络名尚未统一（显示板 `TM1620_*`、主控板 `TM1622B_*`）；③ 显示板已换 HT1620（1/3 Bias + 4 COM、电荷泵 VEE=-VDD/2、32.768 kHz 晶振），玻璃 32 脚全部接线，旧 TM1622B 的 Duty/Bias 与 VOP 不足问题消除；④ 按键实物未标 SET/UP/DOWN，核对后改 `app_menu.h` 三行宏；⑤ JHM1400F 上板核对 SPI 模式与 OTP 的 CPOL/CPHA（默认 0/0）、CSB/SCK/SDI/SDO 与 PA4~PA7 一一对应；⑥ RS485 的 DE 与 /RE 并接，发送结束必须及时拉低 PA8。U4 丝印型号（CIU32F032K8Tx vs CIU32F646K8T7）仍待核实。
