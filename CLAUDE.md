# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目定位

**2088** 的固件工程，目标器件 **CIU32F032x8**（CEC 华大，Cortex-M0+，无 FPU，64 KB Flash / 6 KB SRAM），内核 **RT-Thread Nano v4.1.1**，控制台为 **SEGGER RTT**。

当前已实现：RT-Thread Nano 移植（时钟/IWDG/SysTick/RTT/HardFault）、板级 I/O、分层显示（菜单状态机 → 页面模型 → 显示服务 → 屏幕后端；后端由 `DPS_DISPLAY_PANEL` 条件编译选择，现有 LCM59020 段码屏（HT1620）后端并预留 ST7567 128×64 点阵屏后端，菜单逻辑与主值显示逻辑不随屏变化）、压力 ADC 采集与传感器抽象（JHM1400F 硬件 SPI1；曲面模型换算，内部压力单位 kPa）、GX1832 单总线温度采集、标定接口层 `app_cal`（会话、校验、稳定采集、拟合、提交；按键菜单与 485 共用）与生产菜单里的 P96 温度补偿标定、P97 单温度多点拟合、**按《BS-9Y 按键调试说明书》重做的菜单**（5 位 PIN 进入普通/高级/生产三级菜单，3 字符提示、End=SAVE/NSAVE、60 s 超时、测量态长按 SET 5 s PV 清零；生产菜单含 LIn/AdL~AdH 校正点与 P96/P97 厂级项）、参数工作副本与 End=SAVE 统一提交（`PARAM_VERSION=11`，含 11 种单位/0~4 位小数/COE/oFS/FIL/ZrO/dAL/SHO/PGA），测量处理（COE/oFS → FIL → ZrO → dAL → SHO 百分比 → Unt/dot 显示换算；重量换算已删除）、日志服务（并入菜单线程）、**RS485 / Modbus RTU 从站（UART2 + 独立 485 线程；寄存器表为草案 v0，含 485 标定前端、8 档波特率与校验位）**、**RS485 Bootloader（`Bootloader/`，应用搬到 `0x08002000`，Modbus 0x0022 或 KEY2+KEY3 进入升级模式）与 Tauri 2 上位机升级工具（`host/`）**。各层职责与关键约定见下文对应章节。**报警逻辑（E.3～E.5）、指示灯驱动、继电器输出与两路光耦输入（原 E.1/E.2 防挤压）均已按项目需求删除；重量换算逻辑也已删除，P96/P97 保留为厂级配置项。**

**尚未实现**：正式 Modbus 寄存器表（协议文档未定，当前为草案 v0，见 `../DOC/Modbus寄存器表_2088_草案.md`）。

资料位置（工程根同级目录，不是仓库内）：

- `../CIU32F032_STDLib_V1.0.1/CIU32F032 STD用户手册.chm` —— 寄存器级手册
- `../CIU32F032_STDLib_V1.0.1/App/BSP/STDLib/{Include,Source}/std_*.{h,c}` —— 厂商 STD 驱动源码（本工程 `App/BSP/STDLib/` 的上游原件）
- `../CIU32F032_STDLib_V1.0.1/Projects/<外设>/<案例>/` —— 每个外设的可编译官方示例
- `../DOC/CS1237_ADC_规格书.md` —— CS1237 压力 ADC 用户手册（已从新板固件移除，仅作历史资料）
- `../DOC/JHM1400F_SDK/` —— JHM1400F 压力 ADC 资料：`JHM1400F_Datasheet.md`（SPI 时序 6.3 节、命令集 6.5 节、状态字 6.4 节）、`JHM1400F_例程使用说明.md`、两个 STM32 硬件 SPI 例程（`Src/jhm.c` 是 `jhm1400.c` 命令流程的蓝本）
- `../DOC/HT1620_HT1620G.md`、`../DOC/LCM59020_段码排布说明.md` —— 新板段码屏的控制器/玻璃资料（见 `ht1620.c` / `display_lcm59020.c`）；`../DOC/TM1622B_规格书.md` 为上一版显示板（TM1622B）资料，`../DOC/ZKYD-COG12864B-035.md` 是屏幕 B（ST7567 128×64 点阵屏）的模组资料（后端 `display_st7567.c` 已预留、未启用，见“显示层”一节），`参考/u8g2-master/` 是它所用的 u8g2 上游参考；当前硬件上用不到这两份
- `../原理图/屏幕59020/` —— `2088GTTRS485-1.SchDoc`（显示板）+ `2088GTTRS485-1_原理图说明.md`、`2088GTTRS485.SchDoc`（主控板）+ `2088GTTRS485_原理图说明.md`（2026-12-07 修订版）；段表/引脚以这两份说明和 SchDoc 为准
- `../DOC/Modbus寄存器表_2088_草案.md` —— 485 寄存器表草案 v0（已按新菜单参数重排）。**以 `app_modbus.c` 的 `s_regs[]` 为准**：实时/设备信息 0x0000~0x0007，普通/高级参数 0x0015~0x001F（Adr/bot/Pty/FIL/零点/Unt/dot/SHO/dAL/COE/LAg），生产参数 0x0030~0x0039（oFS/dPL/dPH/bSL/bSH/PGA/LIn/ZrO/工厂 Unt/dot），动作 0x0020/0x0021，485 标定 0x0200~0x0209。0x0003（原重量）与 0x0008（原报警事件）已删除未映射；3.5 节保留 485 标定流程。正式协议到了改表和文档，引擎不动。同平台的完整参考实现见 `d:/software/huqiyang_git/MiGan/DOC/Modbus寄存器表.md`

> 原工程的 `../DOC/硬件连接说明.md`、`../DOC/产品需求说明.md`、`../DOC/CIU32F032x6x8数据手册_V1.5.md`、`../DOC/多点标定与温度补偿算法.md` **未随新工程保留**。`dps_board.h` 的引脚/有效电平、`param.h` 的参数定义目前只能从代码注释反推；若补回这些文档，请同步更新本节及正文引用。查引脚复用时，同级项目里有一份数据手册可用：`d:/software/huqiyang_git/MiGan/DOC/CIU32F032x6x8数据手册_V1.5.md`（表 3-2 端口复用功能映射）。

仓库内 `README.md`（构建/使用说明）与 `architecture.md`（架构拆解）可作背景阅读，但部分内容已落后于代码，**不要直接引用其中的数字**：README 仍写 `DPS_USING_RTT` 默认 0（现为 1）、CS1237 迁移前的体积基线，开头仍称“尚未包含 Modbus/RS485”（实际已实现），并保留数码管/`bsp_seg_*`/`app_menu_set_normal_value()`/HX710B 的历史段落；`architecture.md` 是 HX710B 时代的拆解（文件头已标历史）。参数布局以代码为准（当前 `PARAM_VERSION=11`；旧 P 号菜单与重量字段已删除）。与代码冲突时一律以代码为准。

## 外设开发：先查数据手册和 SDK（强制）

实现或调试任何外设之前，先查官方资料，不要凭记忆、也不要按 STM32/GD32 的习惯猜寄存器：

- `../CIU32F032_STDLib_V1.0.1/App/BSP/STDLib/{Include,Source}/std_*.{h,c}` —— 厂商 STD 驱动源码，是本工程 `App/BSP/STDLib/` 的上游原件。调用前先读 API 声明与实现，确认参数含义、中断/状态标志的清除顺序。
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
| Keil MDK（AC5 + MicroLib，C99，`--split_sections`） | `App/MDK/2088.uvprojx`（段码屏） | `App/MDK/Objects/2088.axf\|hex` |
| Keil 点阵屏工程（可选，需放回 u8g2 源码） | `App/MDK/2088_ST7567.uvprojx` | `App/MDK/Objects_ST7567/2088_ST7567.axf\|hex` |
| Keil Bootloader（独立镜像，入口 `0x08000000`，仅 Keil 工程） | `Bootloader/MDK/2088BL.uvprojx` | `Bootloader/MDK/Objects/2088BL.axf\|hex` |
| EIDE（VS Code） | `eide/.eide/eide.yml` 或 `App/MDK/.eide/eide.yml` | 对应 `eide/build/2088/` 或 `App/MDK/build/2088/` 下的 `2088.axf\|hex` |

**Keil 命令行构建**

```bash
cd "App/MDK"
"D:/keil_stm32/UV4/UV4.exe" -b 2088.uvprojx -j0 -o build_log.txt
```

**Bootloader 命令行构建**（分区/协议/上位机见下文“Bootloader 与上位机”一节）

```bash
cd "Bootloader/MDK"
"D:/keil_stm32/UV4/UV4.exe" -b 2088BL.uvprojx -j0 -o build_log.txt
```

点阵屏使用单独的 `2088_ST7567.uvprojx`，不是同一工程的另一个 Target。仓库默认只带段码屏工程所需的源码；使用点阵屏时先把 u8g2 源码放回 `App/u8g2/`，再构建该工程。

成功判据：退出码 0，且 `build_log.txt` 中出现 `0 Error(s)`。

**Keil 命令行烧录**

```bash
cd "App/MDK"
"D:/keil_stm32/UV4/UV4.exe" -f 2088.uvprojx -j0 -o flash_log.txt
```

成功判据：日志以 `Erase Done. Programming Done. Verify OK` 结束。

**EIDE 构建/烧录**：本机没有独立的 EIDE 命令行程序，只能用 VS Code 打开工作区后执行预定义任务 `build`、`flash`、`build and flash`、`rebuild`、`clean`（分别定义在 `eide/.vscode/tasks.json` 与 `App/MDK/.vscode/tasks.json`）。器件包已随仓库放在 `eide/.pack/` 与 `eide/.cmsis/` 下，无需联网安装。

> **仓库里有两份 EIDE 工程**：`eide/.eide/eide.yml`（工作区 `eide/2088.code-workspace`，跟踪在仓库中，含随仓库携带的 `.pack/`、`.cmsis/`）和 `App/MDK/.eide/eide.yml`（工作区 `App/MDK/2088.code-workspace`，产物在 `App/MDK/build/2088/`，2026-11-26 已构建通过；该文件现已随仓库跟踪）。两份工程的 `virtualFolder` 相互独立，新增 `.c` 文件必须按**当前实际打开的工程**登记；不确定用哪份时两处都加，避免 `L6218E: Undefined symbol`。`App/MDK/.cmsis/` 是 EIDE 生成的器件缓存（大量文件），不要提交。

> **EIDE Target（切屏开关）**：两份 EIDE 工程各有两个 Target，用工具栏的目标按钮选择：`2088` = 段码屏（`-D DPS_DISPLAY_PANEL=0`，`excludeList` 排除 `App/u8g2` 和 `display_st7567.c`），`2088_ST7567` = 点阵屏（`-D DPS_DISPLAY_PANEL=1`，带 u8g2 包含路径和这两个可选源）。两者只有屏幕相关设置不同，其余工具链、存储布局、下载配置必须保持一致（改了一个要同步另一个）。Keil 用两份工程文件切换：`2088.uvprojx` 不含可选文件，`2088_ST7567.uvprojx` 含；两边非屏幕设置同样要保持一致。仓库默认不带 `App/u8g2/` 源码，点阵屏工程在文件放回前不能构建，段码屏工程不受影响。`DPS_DISPLAY_PANEL` 带 `#ifndef`，所以 EIDE 的 `-D` 优先于 `rtconfig.h` 的默认值；派生宏 `DPS_DISPLAY_LCM59020` / `DPS_DISPLAY_ST7567` 会 `#undef` 掉命令行定义，旧的 `-D DPS_DISPLAY_LCM59020=1` 不起作用，不要再写。`App/MDK/.eide/eide.yml` 已随仓库跟踪，但它仍是 EIDE 会写回的文件，从外部修改它的注意事项见下一段。
>
> EIDE 会把内存里的工程写回 `eide.yml`，**Reload Window 的停用阶段也会写一次**。对正在 EIDE 里打开的工程（通常是 `App/MDK/.eide/eide.yml`），“外部改完再重载”无效——改动会被停用时的写回覆盖（2026-12-08 试了两次都这样）。可行做法：写入后立刻把文件设为只读（`attrib +R`），再 Reload Window，新窗口读到新内容后尽快解除（`attrib -R`，只读期间 EIDE 存不了工程）；最稳妥还是在 EIDE 界面里改。没在 EIDE 里打开的工程（`eide/.eide/eide.yml`）可以直接改。两份工程要同步。

**测试**：工程没有测试框架，也没有自动化测试。验证方式是编译干净 + 在目标板上通过 RTT 观察行为（`DPS_USING_RTT=1` 编译后用 J-Link RTT Viewer / rtt 工具连通道 0）。标定算法另有两级自检：
- PC：`python tools/cal_surface_ref.py --synthetic`（默认模式，纯 Python，不依赖 numpy）；`python tools/cal_surface_ref.py --csv <file>` 读取 p,t,u 三列实测标定数据并输出拟合系数（与固件同口径）；板端 P96 标定结束时会逐点打印 `cal: p,t,u`，把整段 RTT 输出直接存成文件也能读；
- 板端：`DPS_USING_SENSOR_FIT=1`、`DPS_USING_CAL_SELFTEST=1`、`DPS_USING_LOG=0`（6 KB SRAM 限制；`sensor_cal.c` 对 `SELFTEST=1 && LOG=1` 有 `#error` 保护），启动后 RTT 应输出 `cal selftest: PASS ...`、`cal single: PASS ...`、`cal temp grid: PASS ...`、`cal api: PASS ...` 和 `cal bench ...`。自检构建的 main 栈是 896 B（调用链实测 788 B，512 B 不够）；
- 段码表：`python -I tools/lcd_map_check.py`（把 `display_lcm59020.c` 的映射与 `../DOC/LCM59020_段码排布说明.md` 逐格比对，当前全部接线的 111 个单元一致：8 位数码管 × 7 段 + 55 个符号）。
- 485/Modbus：板端 `DPS_MODBUS_SELFTEST=1` + `DPS_USING_LOG=0`（自检构建的 main 栈 640 B，避免与日志服务争 SRAM，`app_modbus.c` 有 `#error` 保护），启动输出 `modbus selftest: PASS`（不接主站也能跑）；联调用 USB-RS485 适配器执行 `python tools/modbus_test.py --port COMx`（冒烟：读实时/参数、写 dot 回读、越界异常），`--scan` 扫描地址与 8 档波特率，`--cal` 走一遍 485 标定（设备自采）。寄存器与示例帧（CRC 已复核）见 `../DOC/Modbus寄存器表_2088_草案.md`。
- Bootloader / 发布：`Bootloader/MDK/2088BL.uvprojx` 构建 0 Error 且 ROM ≤ `0x1E00`；应用的 Load Region 从 `0x08002000` 起且不越过 `0x0800FC00`（看 `App/MDK/Listings/2088.map`）。`python -I -m py_compile tools/bl_flash.py tools/build_release.py tools/modbus_test.py`；`python tools/build_release.py --skip-build --out <临时目录>` 不接板即可验证发布包/加密升级包生成（未构建上位机安装包时会提示缺少安装包）。上位机 `host/` 需 Node.js + Rust：`cd host && npm install && npm run tauri build`，Rust 协议单元测试 `cd host/src-tauri && cargo test`（不接设备）。
- 显示上板：把 `rtconfig.h` 的 `DPS_DISPLAY_SELFTEST` 设为 1，通用自检图应在 D1~D5 显示 `12345`、MPa 单位、全部语义图标和半量程刻度；需要逐段核对时再调用 `lcm59020_test_pattern()`（D1~D8 显示 `12345678`，点亮全部 X/S 符号，含 S22~S24）。
- 显示分层（两块屏）：`app_menu.c`、`app_menu_view.c`、`display.c`、`main.c` 必须与屏无关，改动显示相关代码后做一次语法检查——在仓库根 `Template/` 执行 `arm-none-eabi-gcc -fsyntax-only -mcpu=cortex-m0plus -mthumb -DCIU32F032 -DDPS_DISPLAY_PANEL=1 -IDrivers/CMSIS/Core -IDrivers/CMSIS/Device -IApp/BSP/STDLib/Include -IApp/Include -IApp/User -IApp/BSP -IApp/Middle/rtthread-nano/rt-thread/include -IApp/Middle/segger-rtt/RTT -IApp/Middle/segger-rtt/Config App/User/app_menu.c App/User/app_menu_view.c App/User/display.c App/User/main.c`（`arm-none-eabi-gcc` 若不在 PATH，用 EIDE 自带的 GCC，位于 `C:\Users\jy\.eide\tools\gcc_arm\bin`），四个文件应零错误；`-DDPS_DISPLAY_PANEL=2` 应触发 `display.h` 的 `#error`。

**体积基线**（Keil 命令行构建）：

| 配置 | Code | RO | RW | ZI | RAM 余量 |
|---|---|---|---|---|---|
| 默认构建（RTT=1、LOG=1、FIT=1、RS485=1，屏幕 A，`-O3`，当前配置；2026-12-23 合并 Bootloader/上位机后） | 41812 | 3492 | 376 | 5328 | 432 |
| Bootloader（`Bootloader/MDK/2088BL.uvprojx`，`-O3`，2026-12-23） | 4948 | 300 | 24 | 1176 | IROM 上限 `0x1E00`（ROM 5272 B） |
| 参考：菜单重做后（2026-12-22，`-O3`） | 37854 | 3354 | 360 | 5328 | 456 |
| 参考：菜单重做前默认构建（2026-12-08，`-O3`） | 33900 | 1856 | 320 | 4768 | 1056 |
| EIDE Target `2088_ST7567`（菜单重做前，屏幕 B，引脚为占位值，`-O3`） | 39588 | 4144 | 344 | 5016 | 784 |
| 参考：屏幕 A `-O0`（2026-12-08 之前的默认） | 42798 | 2058 | 332 | 4772 | 1040 |
| 参考：屏幕 B `-O1` | 42072 | 4144 | 344 | 5016 | 784 |
| 参考：屏幕 B `-O0` | 50562 | 4406 | 356 | 5012 | 776 |
| `DPS_USING_LOG=0`（`-O0` 旧基线） | 43620 | 2056 | 348 | 4780 | 1016 |
| `DPS_USING_RTT=0`（`-O0` 旧基线） | 43016 | 2056 | 348 | 4564 | 1232 |
| `DPS_USING_SENSOR_FIT=0` + `DPS_USING_RS485=0`（`-O0` 旧基线） | 28164 | 1408 | 296 | 3400 | 2448 |

默认行为 2026-12-07 精简后重测：删除旧参数布局迁移、三点标定兼容路径与 Modbus 调试快照，默认构建 ROM 49344→45080（−4264 B，剩余 19432 B / 30%）；**其余三行为同日旧基线，只作量级参考**。2026-12-08 显示分层重构（段码排版从视图层下沉到段码后端）后默认构建 Code 42970→42798、ZI 4780→4772，ROM 44928 B（剩余 19584 B）。2026-12-22 按 BS-9Y 说明书重做菜单/参数/测量后（`PARAM_VERSION=11`，删除重量，增加 PGA/标定采点/前台显示层），默认构建 Code 37854、RO 3354、RW 360、ZI 5328：**RAM 余量降到 456 B（7%）**，新增的开销主要是 `s_work` 工作副本（176 B）、菜单临时表与新的参数/视图/显示逻辑；进一步裁剪可考虑把菜单工作副本改为按需临时结构或合并与 `s_param` 互斥的缓冲区，但当前编译与线程栈仍通过。2026-12-23 P0/P1 修复后默认构建 Code 41670、RO 3466、RW 376、ZI 5328（ROM 45512 B，RAM 余量 440 B）：新增事务式参数提交/暂存区复用 `s_record`、485 写入校验与动作原子性、会话互斥标志、动态 dot 限制与显示上下限；未新增参数布局字段（`PARAM_VERSION` 仍为 11）。目录拆分为 `App/User`/`App/BSP` 并把线程入口集中到 `main.c` 后，Code 41670→41700、RO 3466→3468、RW/ZI 不变，增量来自 service 包装和统一的线程启动代码；随后合并重复的线程启动代码，Code 降到 41576。2026-12-23 合并 Bootloader/上位机（应用 IROM 搬到 `0x08002000`/`0xDC00`、IRAM 缩到 `0x17F8` 留握手区，`app_modbus.c` 增加 0x0022/0x0023 动作并引用 `Bootloader/Include/bl_layout.h`）后默认构建 Code 41812、RO 3492、RW 376、ZI 5328（ROM 45380 B，RAM 余量 432 B）。

> ROM 一列取 map 里的 `Total ROM Size (Code + RO Data + RW Data)`，它比 `Code+RO+RW` 少 260~290 B（不含不可加载段）；RAM 一列 = RW + ZI。**优化等级三处统一为 `-O3`**（Keil `<Optim>4`、两份 EIDE 工程 `level-3`；`<Optim>4` 的产物与 `armcc -O3` 逐字节等大，已验证）。改到 `-O3` 后：屏幕 A ROM 44928→35828（−9100，剩余 28684 B），屏幕 B ROM 55036→43804（−11232，剩余 20708 B）；`-O3` 相对 `-O1` 对屏幕 B 只再省 2484 B（`-O2` 与 `-O3` 几乎相同，`app_menu.o` 5916 vs 5908）。

RAM = RW + ZI，可用 6136 B（`0x20000000`~`0x200017F7`；最后 8 B `0x200017F8` 留给 Bootloader 握手区，工程 IRAM 为 `0x17F8`）。默认构建（`-O3`）剩 **432 B（7%）**（2026-12-23 合并 Bootloader/上位机后）；屏幕 B 上次测量剩 784 B（菜单重做前，未重测）。2026-12-07 的内存裁剪（默认构建 RAM 6064→5152、Flash 48388→47272）：日志线程并入菜单线程（−568 B）、`RT_THREAD_PRIORITY_MAX` 32→8（−192 B）、关闭未用 IPC（信号量/邮箱/消息队列，−48 B）、idle 栈 192→128（−64 B）、RTT 下行 32→16（−16 B）、FIT=1 时条件编译剔除 P99 标定链（−24 B）。还可按需使用：`DPS_USING_RS485=0`（省 485 线程栈/TCB/缓冲约 700 B）；`SENSOR_CAL_T_POINTS_MAX` 7→4、`P_POINTS_MAX` 8→6（网格约 −148 B，需同步 PC 脚本与 `APP_CAL_N_MAX`）；线程栈按实测水位收紧（最多约 270 B，须先上板测水位）；`param_save()` 直接以 `s_param` 为源写 Flash（可省 `s_record` 136 B，改动掉电安全路径，风险最高）。发布版关掉日志服务和 RTT 现在只省约 0.35 KB（日志线程栈已经不存在）。已做过的小裁剪：RTT 上行缓冲 256→128、下行 64→16、关闭 `RT_USING_EVENT`（每 TCB 省 8 B）、测量栈 512→448。

**线程栈**：预算规则是 Keil `--callgraph` 的最大调用链深度 **+ 64 B**（中断栈帧 32 B 压在线程自己的 PSP 栈上，PendSV 再保存 r4-r11 的 32 B）+ 余量。**优化等级会改变每个函数的栈帧（可升可降），换等级必须重跑本节**。2026-12-22 菜单重做后实测（`-O3` 为当前配置，默认屏幕 A）：

| 线程 | 配置的栈 | callgraph 最深 | 最深链 |
|---|---|---|---|
| 菜单 `menu`（默认屏幕 A，`-O3`） | 768 | **652** | 拟合链 `menu_thread_entry → app_menu_service → menu_update_state → menu_tcal_poll → menu_tcal_finish → app_cal_fit → sensor_cal_fit_auto → sensor_cal_fit → cal_fit_stage2 → cal_solve → 软浮点`；加 64 B 后 716 B，余量 52 B（仍最紧）。AdL~AdH 的 `menu_cal_poll`/`sensor_cal_fit_single` 链与 P96 同量级 |
| 菜单 `menu`（点阵屏，`-O3`） | 768 | 508（显示链，菜单重做前；新 PIN/ITEM/CHOICE 版面未重测） | `menu_view_refresh → app_menu_view_show → display_screen_show → st7567_show_screen → …` |
| 菜单 `menu`（点阵屏，`-O1`） | 768 | 596 | 显示链为最坏；`st7567_show_screen` 经 ops 函数指针调用，Keil 的静态 callgraph 追踪不到，要手工加进链里 |
| 菜单 `menu`（点阵屏，`-O0`） | 768 | 656 | 同上 |
| 485 `modbus` | 448 | 260（`-O3`）/ 348（`-O0`） | `modbus_thread_entry → app_modbus_service → app_modbus_handle → modbus_write_single → modbus_exec_action → rt_kprintf`；最大写帧链 `modbus_write_multiple → modbus_param_finalize → param_validate → app_measure_dot_limit` 为 200 B |
| main（默认） | 384 | 240（`-O3`）/ 284（`-O0`） | `main_thread_entry → main → app_modbus_init → rt_thread_init → …` |
| main（自检构建） | 896 | 788（`-O0`） | `main → sensor_cal_selftest → sensor_cal_fit_auto → …` |
| 测量 `measure` | 448 | 300（`-O3`，菜单重做后）/ 364（`-O0`） | `measure_thread_entry → sensor_read → sensor_pressure_from_raw → sensor_cal_eval → 软浮点` |
| idle | 128 | 16（`-O3`）/ 32（`-O0`） | 喂狗钩子 |
| 中断（MSP 512 B） | 512 | 96 最高（SysTick） | `SysTick_Handler → rt_os_tick_callback → rt_tick_increase → rt_timer_check`；UART2 24 B、HardFault 112 B |

日志服务 `app_log_service()` 运行在菜单线程，最深 332 B（`app_log_report → rt_snprintf`），小于菜单线程的 652 B，不单独占栈；`DPS_USING_LOG=0` 或 `DPS_USING_RTT=0` 时整段条件编译剔除。

## 新增源文件的登记——最常见的链接错误

每个新增的 `.c` 文件必须在**两处**登记：

1. `App/MDK/2088.uvprojx`（加入对应分组）
2. 当前使用的 EIDE 工程（`eide/.eide/eide.yml`；若打开的是 `App/MDK/2088.code-workspace`，则是 `App/MDK/.eide/eide.yml`）的 `virtualFolder`

只改一处，另一套构建就会报 `L6218E: Undefined symbol`。注意 `eide.yml` 的 `srcDirs` 为空数组，**只有显式列在 `virtualFolder` 里的文件才会被编译**——把文件丢进源码目录本身不起作用。根 `.gitignore` 仍列着 `App/MDK/2088.uvprojx` / `2088.uvoptx`，但两者已被 git 跟踪（`.gitignore` 只影响未跟踪文件），改动照常提交。

显示后端有两个文件：`display_lcm59020.c`（屏幕 A，当前硬件）与 `display_st7567.c`（屏幕 B，已登记，未选中时被 `#if DPS_DISPLAY_ST7567` 整体剔除）。`display_st7567.c` 使用的 u8g2 源码不在仓库默认文件中，只登记在 `2088_ST7567.uvprojx` 和两份 EIDE 工程的 `2088_ST7567` Target；段码屏工程不登记、不编译也不包含它们。要启用点阵屏，先把 u8g2 源码放回 `App/u8g2/`，再切换工程或 Target。`tm1622b.c`、`cs1237.c`、`sensor_cs1237.c` 保留在磁盘但**不登记到工程**（`tm1622b.c` 是上一版 TM1622B 显示板驱动）；新增文件（如 `ht1620.c`、`gx1832.c`、`bsp_rs485.c`、`app_modbus.c`）必须同时登记 `2088.uvprojx` 和两份 `eide.yml`。Keil 的 C 编译器 MiscControls 为 `--split_sections --diag_suppress=1`（后者用于压掉 u8g2 源文件“末行无换行”的 `#1-D` 警告，EIDE 工程里对应 `--diag_suppress=1 --diag_suppress=1295`），未引用的函数由链接器丢弃。

EIDE 的坑：从外部编辑 `eide.yml` 后，构建前必须 **Reload Window**（或重新打开工程），否则 EIDE 会用内存里的旧工程覆盖 YAML，把外部加的条目丢掉。通过 EIDE 界面添加最稳妥。

Bootloader 的源文件只需登记 `Bootloader/MDK/2088BL.uvprojx`（它没有 EIDE 工程）；`host/`、`tools/` 不参与固件构建。

## 运行时架构

启动链：

```
startup.s  →  SystemInit (Drivers/CMSIS/Device/system.c)  →  rtthread_startup()
           →  rt_hw_board_init()（App/BSP/board.c）     →  main()（App/User/main.c）
```

`rt_hw_board_init()` 的顺序是刻意安排的，不可随意调整：

1. `iwdg_init()` —— 看门狗最先启动（约 4.1 s 超时），使后续任何初始化死等都能被复位救回
2. `system_clock_config()` —— RCH 48 MHz
3. `SysTick_Config(SystemCoreClock / RT_TICK_PER_SECOND)` —— 1 ms 节拍（`RT_TICK_PER_SECOND == 1000`）
4. 控制台 / 堆初始化（仅当打开 `RT_USING_HEAP` 时才初始化堆）

`main()` 的顺序同样是依赖顺序：喂狗钩子 → 复位原因 → `bsp_key_init()` → `bsp_rs485_init()` → `display_init(DISPLAY_DEFAULT_OPS)` →（可选，`DPS_DISPLAY_SELFTEST=1` 时）`display_test_pattern()` → `sensor_init(SENSOR_DEFAULT_OPS)` → `sensor_temp_init()` → `param_init()` → `app_modbus_init()` →（可选，`DPS_USING_CAL_SELFTEST=1` 时）`sensor_cal_selftest()`、`app_cal_selftest()` → `app_menu_init()` → `app_log_init()` → 统一创建并启动菜单、485、测量线程。依赖关系：`bsp_rs485_init()` 必须在 `app_modbus_init()` 之前（UART2 先就绪），`app_modbus_init()` 在 `param_init()` 之后（读 Adr/bot/Pty），`sensor_temp_init()` 在 `sensor_init()` 之后（后者会清空温度状态）。

时钟细节：AHB 与 APB 均不分频，因此 PCLK = 48 MHz。**LPUART1 是例外**——它的内核时钟是 RCH 经预分频（常用 /2 ≈ 24 MHz），而 UART1/UART2 直接使用 PCLK。两者的波特率配置不能互相照抄。

### 无堆、静态线程模型

`RT_USING_HEAP` **关闭**，`rt_thread_create()` 与 `rt_malloc()` 都不可用。线程必须用 `rt_thread_init()` 配静态 TCB 和静态栈数组创建。**全部应用线程的入口、TCB、栈、优先级和启动都集中在 `main.c`**：测量线程直接执行采样逻辑，菜单与 485 线程只调用 `app_menu_service()` / `app_modbus_service()` 并按周期或返回值等待，业务模块不再创建线程。`main.c` 文件尾有可直接复制的模板。

现有线程（优先级数字越小越高；`RT_THREAD_PRIORITY_MAX=8`，main 由内核按 `MAX/3` 自动取 2）：

| 线程 | 优先级 | 栈 | 周期 | 职责 |
|---|---|---|---|---|
| main | 2（自动） | 384 B | — | 初始化 + 保活 |
| 菜单 `menu` | 3 | 512 B（FIT=0）/ 768 B（FIT=1，当前） | 10 ms | 扫描按键、推进 BS-9Y 三级菜单（PIN/浏览/编辑/选择/PV 清零）、在工作副本上编辑并在 End=SAVE 提交、AdL~AdH 与 P96/P97 标定前端；每轮调用 `app_cal_service()` 执行 485 前端挂起的拟合，并调用 `app_log_service()` 输出日志 |
| 测量 `measure` | 4 | 448 B | 100 ms | 读压力 ADC（JHM1400F）+ GX1832 温度状态机；按 COE/oFS/FIL/ZrO/dAL 与 Unt/dot 处理测量值；`sensor_read()` 内按 PGA 变化写 AFE 增益 |
| 485 `modbus` | 5 | 448 B | 1~5 ms | UART2 字节收发后的 Modbus RTU 从站：判帧、寄存器读写、参数落盘、485 标定前端（设备自采）；`DPS_USING_RS485=0` 时不存在 |
| idle | 7（自动） | 128 B | — | 喂狗钩子 |

预算：每个 TCB 实测 120 B（`RT_USING_EVENT` 关闭后），每个线程栈 256–512 B 起步（一次 `rt_kprintf` 约占用 90–150 B 栈深）。`RT_MAIN_THREAD_STACK_SIZE` 已因初始化调用链从 256 提到 384（自检构建 896），不要随意调回。栈大小的核对方法见“构建与烧录”的线程栈表：callgraph 最深调用链 + 64 B 必须小于配置的栈。

**一次采样的数据流（每 100 ms）**

```
压力 ADC 后端（JHM1400F，硬件 SPI1）：
  jhm1400.c 0xAD/0xAC → sensor_jhm1400.c 适配
  → sensor.c 曲面模型换算 − zero_offset
  → app_measure.c COE/oFS → FIL 一阶低通 → ZrO 吸附 → dAL → SHO 百分比 / Unt·dot 显示换算
  → app_log.c 每 500 ms（2 Hz）快照到 RTT（日志服务，运行在菜单线程，不访问总线）

配置流（菜单线程，10 ms 扫描）：bsp_key.c → app_menu.c（BS-9Y PIN/三级菜单，编辑 s_work）→ End=SAVE → 写回参数 + param_save() → Flash A/B 槽
标定流（按键前端）：app_menu.c 生产菜单 AdL~AdH（sensor_cal_fit_single）或 P96/P97 → app_cal.c 接口层 → sensor_cal.c 拟合 → 写 s_work（P96 走 app_cal_abort 释放会话）→ End=SAVE 落盘
标定流（485 前端）：app_modbus.c 标定寄存器 → app_cal.c（OWNER_HOST）→ 拟合请求交菜单线程 app_cal_service()
显示流（菜单线程）：`app_menu_view.c`（页面模型）→ `display_screen_show()` → `display.c` 服务层 → `display_lcm59020.c`（屏幕 A 后端；屏幕 B 为 `display_st7567.c`，由 `DPS_DISPLAY_PANEL` 选择）→ `ht1620.c`
485 流：UART2_IRQHandler → bsp_rs485.c 环形缓冲 → modbus 线程判帧 → app_modbus.c 引擎 → bsp_rs485_send()（DE 时序）
```

所有等待必须使用阻塞接口（`rt_thread_mdelay`、`rt_sem_take` 等）。任何线程如果裸自旋等标志、始终不让出 CPU，就会饿死 idle。

### 延时：不要用 `std_delayus()` / `std_delayms()`

厂商的 `std_delayus()`/`std_delayms()` 直接改写 SysTick 装载值，会破坏 RT-Thread 的 1 ms 节拍（调度与喂狗都受影响）。`board.c` 用 `rt_hw_us_delay()` 覆盖了内核的 `RT_WEAK` 空实现（轮询 `SysTick->VAL` 按 HCLK 计数计时，首次调用缓存每 µs 计数；SysTick 未启动时才退回忙等），位操作类驱动（如 HT1620、GX1832）只用它；毫秒级等待一律 `rt_thread_mdelay()`。**不要改回按循环次数估算的 NOP 忙等**：每次调用的软件除法开销（约 7 µs）叠加以 ~2.3 倍偏慢的循环会把 GX1832 读时隙采样点推到下降沿后 ~37 µs（要求 15 µs 内），温度恒为无效。

### 看门狗与故障恢复

- **IWDG** 在 `rt_hw_board_init()` 中最先启动，之后无法停止，只能靠复位。由 `main()` 注册的空闲线程钩子（`rt_thread_idle_sethook`）喂狗。idle 一旦被饿死（任何线程永久阻塞），芯片约 4.1 s 后复位。调试 halt 是安全的：`iwdg_init()` 使能了 DBG 冻结。
- **HardFault**：`App/BSP/interrupts.c` 强定义覆盖了 `rt_hw_hard_fault_exception()`（libcpu 中是弱定义）。它用裸 RTT 输出压栈现场，不依赖内核或 `rt_kprintf`；通过 PSP 与 MSP 的区分（`context_rvds.S` 按 `EXC_RETURN` bit2 选择）判断线程还是中断上下文，打印后死循环等 IWDG 复位。Cortex-M0+ 没有 CFSR/HFSR，只能给出压栈寄存器现场。
- **复位原因**：`main()` 快照并清除 `RCC->CSR2` 的复位标志（bit0=PVD、bit1=LOCKUP、bit3=NRST、bit4=POR、bit5=SW、bit6=IWDG）并打印。必须直接读寄存器原值：`std_rcc_get_reset_flag()` 返回 bool，拿不到完整信息。

## 参数持久化（`param.c` / `param.h`）

产品参数（文档三级菜单字段 + 零点 + 标定曲面模型）存放在 Flash 最后两页，分区表见 `Bootloader/Include/bl_layout.h`：

```
0x08000000 ~ 0x08001FFF   Bootloader + 启动记录（8 KB，见“Bootloader 与上位机”一节）
0x08002000 ~ 0x0800FBFF   应用代码（uvprojx 与 eide.yml 的 IROM 均为 0x08002000 / 0xDC00）
0x0800FC00 ~ 0x0800FDFF   参数槽 A（512 B 页）
0x0800FE00 ~ 0x0800FFFF   参数槽 B（512 B 页）
```

- 每次保存写**非活动槽**，记录 = 16 B 头（magic/version/size/sequence/crc）+ 176 B 数据 = 192 B（`dps_param_t` 44 个 int32 宽字段，含 `float cal_c[3][3]`）；序号递增 + CRC32（覆盖整条记录，计算时 crc 字段按 0）。写后回读比对，成功才切换活动槽；擦写中掉电则上电回退到旧槽，两槽都坏才回落默认值。当前 `PARAM_VERSION` = 11。
- **事务式提交**：`param_commit()` / `param_commit_checked()` / `param_stage_lock()-commit/cancel()` 均先写 Flash 并回读成功后才更新 RAM `s_param`；失败时 RAM 保持旧值（不再出现“RAM 已改但 Flash 失败”）。暂存区复用 `s_record.value`，不新增缓冲。`param_commit_checked()` 比较 `param_sequence()`，菜单工作副本提交时若参数序号已变（485/标定改过）返回 `PARAM_ERR_CONFLICT`。`param_save()`/`param_factory_reset()` 是 `param_commit()` 的兼容封装。
- **校验与归一化**：`param_validate()` 检查全部字段静态约束（范围、`dPL≠dPH`、`bSL≠bSH`、dot 不超过动态上限、校正点与量程/`LIn` 一致）；`param_normalize()` 处理 dot 自动收紧与校正点重建（`param_init()` 加载后调用，有改动则提交）。菜单与 485 共用 `param_recalc_cal_points()`（改 `LIn/dPL/dPH` 时均分校正点）；485 显式写入超限 dot、`dPL=dPH`、`bSL=bSH` 等返回异常 03 且整帧不生效。
- **只支持当前布局**：`magic`/`version`/`size` 任一不符即视为无合法记录，回落默认值并重写。开发阶段不保留旧布局迁移路径；字段/类型变化时直接递增 `PARAM_VERSION`，已烧录设备的参数会回落默认值（需要重新标定）。
- 写前解锁目标页所在的 WRP 位（`FLASH_SINGLE_WRP_SIZE` = 8 KB 一位，1 = 不保护），写完恢复原 WRP 并重新上锁；不要改成无条件清 WRP。
- `End` 是菜单里的“保存/退出”动作项（SAVE/NSAVE），**不是持久化字段**；`rSt` 是菜单工作副本里的临时项，也不落盘。面板编辑一律改静态工作副本 `s_work`，只有 `End=SAVE` 才通过 `param_commit_checked(&s_work, s_work_seq)` 整体提交（`rSt=1` 时先检查序号再 `param_factory_reset()`）；冲突/失败时回浏览保留 `s_work` 并提示 `E-2`，NSAVE/60 s 超时全部丢弃；成功才 `app_measure_reset()`。
- **内部压力统一使用 kPa**（1 kPa = 0.01 MPa 的 1/10）。`sensor_value_t.pressure`、`app_measure_t.pressure`、`zero_offset`、oFS/dPL/dPH/bSL/bSH、曲面模型的 `p_center/p_half` 与 `SENSOR_PRESSURE_MAX`（99990 = 99.99 MPa）都是 kPa。**标定页 P96/P97 仍按 0.01 MPa 整数输入**；485 寄存器表也沿用 0.01 MPa，换算只发生在交界处（`app_modbus.c` 的 `modbus_kpa_to_centi_mpa()`/`modbus_centi_mpa_to_kpa()`）。生产菜单的 dPL/dPH/bSL/bSH/AdL~AdH 按**工厂单位/工厂小数位**显示与输入（`app_measure_pressure_to_display()` / `app_measure_display_to_pressure()`）。
- **Unt / dot**（`PARAM_UNIT_*` 共 11 种）：0=MPa 1=kPa 2=Pa 3=bar 4=mbar 5=psi 6=mH2O 7=mmH2O 8=kgf/cm² 9=m 10=mm；小数位 0~4。普通菜单的 `Unt/dot` 编辑 `user_unit/user_dot`，生产菜单的 `Unt/dot` 编辑 `factory_unit/factory_dot`。两者都只影响显示值与单位图标；内部计算、485 实时寄存器与 RTT 日志固定 kPa / 0.01 MPa。**dot 动态上限**由 `app_measure_dot_limit(unit, range_low, range_high)` 按标定范围两端绝对值的较大者换算到当前单位，取能放进 5 位（`99999`）的最大小数位；单位/量程改变时自动收紧未显式改的 dot，菜单/485 显式写入超限 dot 拒绝。显示换算的正上限为 `99999`、负下限按说明书 `-19999`；**负值带符号时 5 位数码管实际只能完整显示到 `-9999`**，放不下的文本在段码后端显示 `----`（不再截断），负下限规格待产品确认。
- **Adr / bot / Pty**：`slave_addr` = 从站地址 1~247，`baud_code` = 0=1200 / 1=2400 / 2=4800 / 3=9600 / 4=19200 / 5=38400 / 6=57600 / 7=115200，`parity` = 0=NONE / 1=EVEN / 2=ODD（8 数据位 + 1 停止位）。非法值由 `app_modbus.c` 回落 1 / 9600 / 无校验；写这三项的应答用旧配置发完，下一轮 `modbus_sync_config()` 切换。
- 其余文档字段：`display_sho`（SHO 0=PV 1=% 2=交替）、`alarm_enable`（dAL 0/1）、`offset`（oFS，kPa）、`coeff_x10000`（COE，1~19999，10000=1.0000）、`filter_level`（FIL 0=直通/1=100 ms/2=500 ms）、`endianness`（LAg 0=大端/1=小端，只影响 Modbus 实时读值字节序）、`prod_id`（dAt 0~99999）、`range_low/range_high`（dPL/dPH）、`pga`（PGA 1~128）、`cal_point_count`（LIn 2/3/5）、`cal_point_pressure[5]`（AdL/Ad1~Ad3/AdH 各点压力，kPa）、`range_out_low/range_out_high`（bSL/bSH，改 dPL/dPH 时自动跟随）、`zero_suppress`（ZrO 0~100，单位 0.01%，即 0~1.00%）。
- 标定模型的有效性由 `sensor_cal_model_is_valid()` 判定（`cal_model_m/n` 非 0 且在合法范围），默认全 0 即无效（设备呈“未标定”）。
- `zero_offset` 是 PV 清零（或 485 0x0020）写入的零点（kPa），`sensor_read()` 在曲面模型换算后整体减去。`zero_offset_backup`/`zero_backup_valid` 保存清零前的旧零点：测量态长按 SET 5 s 的 **PV 清零 YES** 写入当前未减零点的压力并备份旧值，**RESET** 恢复备份并清零有效位。P97/P96/AdL~AdH 拟合成功时自动把 `zero_offset` 与备份有效位清零（后做的标定覆盖先做的）。
- `cal_model_m/n`、`cal_p_center/half`、`cal_t_center/half`、`cal_c[3][3]` 是多点/温度补偿曲面模型：`cal_model_m=0` 时模型无效；有效时由生产菜单 AdL~AdH（`sensor_cal_fit_single()`）、P97（同上，单温度）、P96（`app_cal_fit()`）或 485 标定（`app_cal_commit()`）写入，`sensor.c` 读取时关中断快照 15 个字段。P97/P96/AdL 共用同一组字段。
- 字段顺序/类型变化会改变掉电存储格式，必须同时递增 `param.c` 的 `PARAM_VERSION`；记录大小必须保持 4 字节整数倍（有编译期断言）。
- `param_save()` 同步阻塞约 3–5 ms，不可在中断中调用；**菜单线程与 485 线程两个写者**通过 `param.c` 内部静态互斥量串行化（`param_init()` 里 `rt_mutex_init`；`param_commit*`/`param_stage_*`/`param_save`/`param_factory_reset` 内取放）。取 `param_stage_lock()` 后同一线程不得再调用任何会取该锁的 param 接口（会自锁），暂存修改完成必须 `param_stage_commit()` 或 `param_stage_cancel()`。
- 默认值在 `param.c` 的 `s_defaults`：Adr=1、bot=3(9600)、Pty=0、Unt=MPa、dot=2、SHO=PV、dAL=0、oFS=0、COE=10000、FIL=1(中)、LAg=0、dAt=0、工厂 Unt=MPa / dot=2、dPL=0 / dPH=99990、PGA=80（当前 AFE 总增益近似值）、LIn=3（压力点按量程均分）、bSL=0 / bSH=99990、ZrO=0、零点 0、模型全 0。**修改参数范围只改 `app_menu.c` 的 `s_normal_items[]`/`s_advanced_items[]`/`s_production_items[]`，改默认值只改 `s_defaults`，改 485 范围改 `app_modbus.c` 的 `s_regs[]`**。
- 改 IROM 起始/大小必须在 `uvprojx` 的 `<Cpu>`/`IROM`/`OCR_RVCT4` 与两份 `eide.yml` 的 `startAddr`/`mem.size` 同步（当前含 `2088.uvprojx` 和 `2088_ST7567.uvprojx` 两个 Keil 工程），并与 `Bootloader/Include/bl_layout.h` 的自检一致；如果越过 `0x0800FC00`，链接出的代码可能覆盖参数页。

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

- `bsp_key.c`：`bsp_key_scan()` 由调用方周期驱动（菜单线程 10 ms），连续 2 次采样一致才认账（约 20 ms，外部另有 10k+100nF 硬件消抖）。提供稳定电平 `bsp_key_is_down()` 和读后清除的按下事件 `bsp_key_pressed_event()`。
- `app_menu.c`：按《BS-9Y 按键调试说明书》实现的三键菜单（**M=SET 功能/确认，S=UP 加/上移，Z=DOWN 移位/减/下移**）。按键映射在 `app_menu.h` 的 `APP_MENU_KEY_SET/UP/DOWN`，已确认对应原理图 **KEY1/KEY2/KEY3**；菜单经 `app_menu_view.c` → `display_screen_show()` 显示，同时保留 RTT 日志（前缀 `menu:`，编辑/超时/标定另有 `menu:` 行）。
- **工作副本与保存语义**：进入任何一级菜单时把 `*param_get()` 拷到静态 `s_work` 并记录 `s_work_seq = param_sequence()`；所有编辑只改 `s_work`，测量/485 使用的仍是 `*param_get()`。只有 `End=SAVE` 才 `param_commit_checked(&s_work, s_work_seq)`（或 `rSt=1` 时先检查序号再 `param_factory_reset()`），成功后调 `app_measure_reset()`；`NSAVE`、60 s 超时、长按 SET 取消全部丢弃本次修改。编辑期间若 485/标定已提交参数（序号变化），`End=SAVE` 报 `E-2` 冲突并留在菜单，不覆盖新参数；485 标定会话（owner HOST）进行中菜单 `SAVE` 同样拒绝。成功/失败用 800 ms 提示态（`SAVED` 或 `E-n`）后回测量态或菜单浏览。
- **测量态**（`MENU_STATE_NORMAL`）：短按 S/Z 循环切换 `SHO`（PV → 百分比 → 交替，立即 `param_stage_lock/stage_commit` 保存）；短按 SET 进入 5 位 PIN 输入页；**长按 SET 5 s** 进入 PV 清零；其余时间显示测量页。
- **PIN 输入**（30 s 无按键退出）：5 位数字前导 0 保留，UP 加当前位，DOWN 短按移位、长按减当前位，SET 确认。`00001`=普通菜单，`00016`=高级菜单，`00066`=生产菜单；其它值或超时回测量态。
- **三级菜单项**（`s_normal_items[]` / `s_advanced_items[]` / `s_production_items[]`，每项 3 字符提示）：
  - 普通：`Adr`(1~247)、`bot`(0~7)、`Pty`(0~2)、`Unt`(0~10)、`dot`(0~4)、`SHO`(PV/PCT/AUT)、`End`(NSAVE/SAVE)；
  - 高级：`dAL`(NO/YES)、`oFS`(压力，用户单位)、`COE`(1~19999，×10000)、`FIL`(LOW/MID/HIGH)、`LAg`(BIG/LIT)、`rSt`(NO/YES，临时项)、`End`；
  - 生产：`dAt`(0~99999)、`Unt`(工厂单位)、`dot`(工厂小数位)、`dPL`/`dPH`(压力，工厂单位)、`PGA`(1~128)、`LIn`(2/3/5)、`AdL`/`Ad1`~`Ad3`/`AdH`（按 LIn 显示 2/3/5 个点）、`bSL`/`bSH`(压力，工厂单位)、`ZrO`(0~100，0.01%)、`dAL`(NO/YES)、`P96`、`P97`、`End`。
- **浏览/编辑**：浏览态 UP/DOWN 循环选项，短按 SET 进入编辑（数值/枚举），长按 SET 取消回测量态；编辑态枚举 UP/DOWN 循环选项，数值项 UP 加当前位，DOWN 短按移位、长按 0.5 s 后减当前位并连发（500 ms 后每 100 ms 连发；带符号项如 oFS 整值 ±1 并随按住加速 10/100/1000）；SET 确认写回 `s_work` 并回浏览；长按 SET 取消本次编辑。**菜单态 60 s 无按键放弃退出**；PIN/PV 清零 30 s；**标定状态（生产 AdL~AdH、P97、P96）不参与超时**。
- **`End`**：UP/DOWN 选 `NSAVE`/`SAVE`，SET 确认；`SAVE` 走 `menu_commit_work()`（`s_work` 序号校验事务提交，或 `rSt=1` 时 `param_factory_reset()`），冲突 `E-2` 回浏览保留工作副本；`NSAVE`/长按 SET 直接丢弃回测量态。
- **PV 清零**（测量态长按 SET 5 s，30 s 超时）：提示 `P=0`，UP/DOWN 选 `NO`/`YES`/`RESET`，SET 确认。`YES` 取 `sensor_get_last_pressure()`（未减零点的当前压力）写入 `zero_offset`，旧零点存入 `zero_offset_backup` 并置 `zero_backup_valid=1`；`RESET` 恢复备份并清有效位（无备份时直接退出提示）。两次操作都走 `param_stage_lock/commit` 事务保存（失败 RAM 保持原零点），成功后 `app_measure_reset()` 并立即落盘；未标定 `E-4`、采样过期 `E-3`、保存失败 `E-1`/`E-2`。零点不改变标定模型，只做整体平移。
- **生产 AdL~AdH 校正点**（`sensor_cal_fit_single()`，不经过 `app_cal` 会话）：进入时设置菜单标定占用标志（`app_cal_set_menu_cal_active(true)`，阻止 485 开始标定/写标定相关参数），退出/完成/失败/取消时清除。每点压力与 A/D 值按 1 s 交替显示（A/D 阶段提示符 `A/D` 闪烁，不隐藏主值）；压力值（AdL/AdH 由 dPL/dPH 固定，Ad1~Ad3 可在工厂单位下用 UP/DOWN 修改，编辑范围按当前工厂单位/小数位与 ±量程动态计算）显示时短按 SET 保存压力并校验校正点单调方向（升/降均可），再启动 `app_cal_acquire_start()`，非阻塞等待最近 5 个新样本极差 ≤5000 计数（3 s 超时）；稳定后显示 A/D 并短按 SET 确认，进入下一点或最后一点拟合。压力序列为递减时，拟合前把压力与原始码同步翻成升序再 `sensor_cal_fit_single()`。拟合成功把模型写入 `s_work`（`cal_model_*`）并清 `zero_offset`/备份有效位，回生产菜单浏览，随 `End=SAVE` 落盘；拟合失败提示 `E-4` 回生产菜单，旧模型不变；长按 SET 取消当前点采点（`app_cal_acquire_cancel()`）并清占用标志。
- **P97 多点拟合标定**（生产菜单末尾 `P97`，单温度 N=1，仅 `DPS_USING_SENSOR_FIT=1`）：选压力点数 M（3~8，默认 5）；每点 UP/DOWN 调压力（0.01 MPa 整数，显示为 MPa 两位小数），短按 SET 后经 `app_cal_acquire_wait()` 等待 5 个新样本极差 ≤5000（约 0.5 s），3 s 未稳定打 `menu: fit point N sample timeout` 并停留当前点；最后一点调用 `sensor_cal_fit_single()`（≥3 点先试 m=3，不通过退回 m=2），通过写 `s_work` 模型、清零 `zero_offset`/备份有效位并回浏览，失败 `E-4` 回浏览；长按 SET 取消。结果随 `End=SAVE` 落盘（不再立即保存）。不经过 `app_cal` 会话，已有 n>1 模型时直接覆盖为单温度模型。
- **P96 温度补偿标定**（生产菜单 `P96`，M×N 网格，仅 `DPS_USING_SENSOR_FIT=1`）：`app_menu.c` 只是按键前端，网格/校验/稳定/拟合在 `app_cal` 接口层。温度无效时不进入（`E-3`）；选 M（3~8，默认 5）、N（2~7，默认 3）后 `app_cal_begin(APP_CAL_OWNER_MENU, m, n)`。每温度点恒温后 SET 启动 `app_cal_temp_capture_start()`，非阻塞等 10 个新样本极差 ≤1.0 ℃（最长 30 min），自动录入温度；每压力点（第 1 行用 UP/DOWN 输入 0.01 MPa，后续行固定）SET 启动 `app_cal_point_capture_start()` 等原始码稳定录入。全部录满后 `app_cal_fit()` 拟合（高阶优先），打印阶数/最大误差与 `cal: p,t,u` 网格行，模型写入 `s_work`、清 `zero_offset`/备份有效位，然后 `app_cal_abort()` 结束会话，回生产菜单浏览；逐点校验失败/等待超时只打 `menu: tcal ...` 日志并停留重试，拟合失败 `E-4` 并释放会话；长按 SET 取消（`app_cal_abort()`）。**P96 的结果也随 `End=SAVE` 落盘**。温度可升温或降温采集。
- **显示**：菜单状态、提示符（D6~D8 的 3 字符）、编辑光标/闪烁、标定进度与操作结果都经页面模型显示，同时保留 RTT 日志（前缀 `menu:`）；具体屏排版见“显示层”一节。
- 当前 `app_menu.c` 的 P96/P97/AdL 只把模型写进 `s_work`，不会在标定结束时直接落 Flash；如果标定后直接 `End=NSAVE` 或超时，模型改动同样丢弃。面板 `Adr/bot/Pty` 与 485 共用同一组参数，`End=SAVE` 后 `modbus_sync_config()` 在 485 线程下一轮生效。

## 显示层（`display.c` / `display_ops_t`）

显示按“页面模型 → 显示服务 → 可替换后端”分层，支持两块屏、由条件编译选择：**屏幕 A = LCM59020 段码屏（HT1620，当前硬件）**，**屏幕 B = ST7567 128×64 点阵屏（ZKYD-COG12864B-035 + u8g2，预留）**。菜单逻辑与主值显示逻辑不随屏变化，**应用/菜单只包含 `display.h`**，不直接调用某个屏的驱动：

| 文件 | 职责 | 随屏变化 |
|---|---|---|
| `app_menu.c` | 菜单状态机（BS-9Y 三级菜单 + 标定前端），只产出 `app_menu_view_info_t` | 否 |
| `app_menu_view.c/h` | 页面模型（中间层）：菜单状态 → `display_screen_t`；数值格式化、单位映射、小数位、进度换算、提示文案、dAL 闪烁相位只在这里做一次 | 否 |
| `display.c/h` | 显示服务：统一 API、编译期选择唯一后端、ops 表 | 否 |
| `display_lcm59020.c/h` | 屏幕 A 后端：LCM59020 段表/字符/语义图标（D1~D8，通用字段 D1~D5、提示区 D6~D8）+ 段码排版 `lcm59020_show_screen()` | 只在本文件 |
| `display_st7567.c/h` | 屏幕 B 后端：按 `display_screen_t` 画 128×64 版面（`tools/ui_design/mockups`）；未启用 | 只在本文件 |
| `ht1620.c/h` | HT1620 控制器：CS#/WR#/RD#/DATA 位操作、32×4 显示 RAM 连续写 | 仅屏幕 A |

- **选择（`rtconfig.h` 的 `DPS_DISPLAY_PANEL`）**：`0` = LCM59020（当前），`1` = ST7567。派生出 `DPS_DISPLAY_LCM59020` / `DPS_DISPLAY_ST7567`（先 `#undef` 再定义，命令行 `-D` 覆盖无效），`display.h` 据此导出 `DISPLAY_DEFAULT_OPS`，取值非法时 `#error`。切屏只改这一个宏（EIDE 里则是用目标按钮选 `2088` / `2088_ST7567`）；新增一块屏 = 新增 `display_<panel>.c` + 在 `display.h` 加一个分支 + 登记三份工程文件。`DPS_DISPLAY_SELFTEST=1` 时 `main()` 调用通用 `display_test_pattern()`。
- **硬性规则**：`app_menu.c`、`app_menu_view.c`、`display.c` 中不得出现 `DPS_DISPLAY_*` 条件编译（`DPS_DISPLAY_SELFTEST` 除外，它只在 `main.c`），也不得包含后端私有头文件；具体屏的位数、7 段字符集、图标映射、版面坐标只允许出现在后端文件里。检查命令见“构建与烧录”的测试一节。
- **页面模型 `display_screen_t`**：屏幕无关。`kind` 选版面（`NORMAL`、`PIN`、`ITEM`、`EDIT`、`CHOICE`，加上标定页的 `COUNT`/`POINT`/`TEMP`，以及旧接口的 `SELECT`/`ENUM`），`number` 保留给标定页区分 P97/P96（菜单项靠 `prompt`），`prompt` 是最多 3 字符的提示（菜单项 `Adr`/`bot`/…、`PIN`、`P=0`、`A/d`、单位短码、`PV`/`PCT`/`AUT` 等），`value` 是主值文本（已格式化，可含 `.` / `-`，也可能是 `----` / `--`），`cursor_pos` 是编辑/ PIN 光标位（`DISPLAY_CURSOR_NONE`=无），`blink_hide` 是闪烁隐藏相位；另有 `unit`、`progress`（0~1000 或 `DISPLAY_PROGRESS_NONE`）、`status_*` / `label` / `sub_label` / `meta_*` / `footer_*` 文本、`dots_*` / `cells_*` 进度、`option*`、`toast*`。点阵后端使用全部字段；段码后端按 `kind` 自己生成短显示，上层不做预排版。
- **ops 表**：`display_ops_t` 含 `init/clear/flush/show_char/set_decimal_point/set_unit/set_icon/set_scale/set_backlight` 和 `digit_count`；LCM59020 的 `digit_count=5`（通用文本字段 D1~D5，硬件 D6~D8 只走面板级接口）。未实现的函数指针可为 `RT_NULL`，`display.c` 安全跳过。
- **通用 API**：`display_show_char/text/uint()`、`display_set_unit()`、`display_set_icon()`、`display_set_scale(0~1000)`、`display_set_decimal_point()`、`display_clear/flush()`。`DISPLAY_MAX_DIGITS=8` 只是格式化缓冲上限，实际可显示位数以后端 `digit_count` 为准。
- **LCM59020 / HT1620**：玻璃为 1/4 Duty、1/3 Bias；驱动用 HT1620 四线（CS#/WR#/**RD#**/DATA，只写，RD# 固定输出高），初始化发 `BIAS 1/3 + 4 COM`（1/4 Duty）；32.768 kHz 晶振作系统时钟，内部电荷泵产生 VEE=-VDD/2（VLCD≈1.5×VDD），偏压满足玻璃 VOP=5.0V 要求。引脚为 `dps_board.h` 的 `DPS_HT1620_*`：PB3=CS/PB4=WR/PB5=RD/PB6=DATA；背光 PB7 高电平点亮（默认打开）。
- **HT1620 显存**：32 个地址（= 芯片 SEG 号）× 4 bit（COM0~COM3），写模式 `101 + 地址 0 + 32×4 bit` 一次连续写完（地址自动递增），整帧约 1.1~1.8 ms。
- **段表编号（重要）**：`LCM59020_段码排布说明.md` 里的 SEG 是 **LCD 自己的标号**，不能直接当芯片 SEG 用；映射只看原理图。显示板 **2026-12-07 修订**后的接线为：**U4 SEG0~SEG27 → U2 PIN5~PIN32（玻璃 SEG1~SEG28，全段连续）**、**U4 SEG28~SEG31 悬空**，即玻璃 SEGn 用芯片 SEG(n−1)（上一版“SEG9 悬空、SEG10 起同名直连”的问题已修正）。`display_lcm59020.c` 的 `s_digit_map`/`s_symbol_map` 已直接写成 **HT1620 SEG 号（0~27）**，`ht1620_write_all()` 从地址 0 连续写 32 个地址，不做二次换算。接线再变时按 `玻璃 SEG = 芯片 SEG + 1` 重算段表，并同步 `tools/lcd_map_check.py` 的 `to_chip()`。
- **段码表**：`s_digit_map`（D1~D8×A~G）和 `s_symbol_map`（X1~X21、S1~S34）按 `../DOC/LCM59020_段码排布说明.md` 第 6 节逐格整理；单位/图标通过 `LCM59020_SYM_*` 别名映射，D1~D4 的点位是 S15~S18；改表后跑 `python -I tools/lcd_map_check.py`（工具按文档 PIN 号比对，当前 111 个单元全部一致）。注意 D6~D8 的 A~D 段 COM 顺序与 D1~D5 相反，以真值表为准。
- **电气/硬件**：HT1620 固定 1/3 Bias + 4 COM，正好匹配玻璃的 1/4 Duty、1/3 Bias；电荷泵 VEE=-VDD/2、CC1/CC2 外接 C6、VEE 外接 C7，VLCD≈4.95V。旧 TM1622B 方案的 Duty/Bias 不匹配与 VOP 不足问题已随换型消除。SEG9 断档已随 12-07 改版消除（见上条）；两板网络名尚未统一：显示板 `TM1620_*`、主控板仍为 `TM1622B_*`（仅命名差异）。
- **段码后端的短显示**：`lcm59020_show_screen()` 在 D6~D8 写 3 字符 `prompt`（`lcm59020_show_prompt()` 调 `show_char(5..7)`），D1~D5 写主值 `value`；`NORMAL`/`ITEM`/`EDIT`/`CHOICE`/`PIN` 都走这一规则，`COUNT`/`POINT`/`TEMP` 无 `prompt` 时沿用旧前缀（`Ft`/`tC`、`F `/`t `、`t`）。`cursor_pos` 有效时在 `blink_hide` 相位灭掉该位（PIN/编辑光标）；`cursor_pos` 为 `NONE` 且 `blink_hide` 时隐藏整段主值（dAL 超量程闪烁）。提示/模板文本用 7 段近似字（`s_char_masks` 已补 A~Z 及常见小写、`/`、`=` 等）；`p` 提示用 `P=0` 近似显示。`lcm59020_show_brief()` 里 `.` 不占位（只有 D1~D4 有点位），文本超过 5 位时截掉尾部；无图标单位（Pa/mbar/mH2O/m/mm）不点图标，由页面模型把短码 `PA`/`MB`/`MH`/`M`/`MM` 放进 `prompt`；有图标单位（MPa/kPa/bar/psi/mmH2O/kgf/cm²/mmHg/℃/mA/%）仍点图标。反馈态（SAVED/E-n）以 `CHOICE` + `prompt`=`SAV`/`Err` 显示。状态栏/标题/页脚/进度点/网格忽略；`set_backlight` 已接 PB7（高=亮）。
- **屏幕 B（ST7567）现状**：`display_st7567.c` 已实现完整的 `display_ops_t` 和 128×64 版面绘制，`2088_ST7567.uvprojx` 与两份 EIDE 工程的 `2088_ST7567` Target 也已保留。u8g2 源码默认不随仓库提供，放回 `App/u8g2/` 后点阵屏工程可以编译链接（2026-12-23 实测 Keil `2088_ST7567.uvprojx`：Code 46584 / RO 5756 / RW 392 / ZI 5504，`0 Error(s), 0 Warning(s)`）；不放回时只有点阵屏工程不能构建，段码屏工程不受影响。**但没有上过板，引脚是占位值**，上板前要做的：
  1. 按 `dps_board.h`“点阵屏”一节核对 `DPS_ST7567_*`。现值沿用旧版占位分配（PB8=SPI2_SCK、PB7=SPI2_MOSI、PB6=CSB、PA15=A0、PB1=RST），只保证符合数据手册表 3-2；它与现有主控板冲突（PB8=KEY1、PB7=背光、PB6=HT1620 DATA），按这组宏编出的固件**不能烧到现有主控板上**。现有主控板的空闲脚凑不出一组完整的硬件 SPI2（MOSI 只在 PA10/PB7/PF2/PF3 的 AF0 与 PF1 的 AF2，SCK 只在 PA0/PB0/PA11/PB8），所以点阵屏必然是另一版硬件；原理图到了只改那一节，并确认点阵屏那版硬件上 KEY1 的去向。
  2. 核对 CSB 有效电平（模组说明与 ST7567 手册冲突，见 `display_st7567.c` 文件头的 `DPS_ST7567_CS_ACTIVE_HIGH`）和 u8g2 驱动变体（画面整体偏 4 列时改 `DPS_ST7567_U8G2_DRIVER`）。
  3. 实测菜单线程栈水位：`-O3`（当前配置）下最深链是拟合链 652 B（见线程栈表），按 +64 B 规则余 52 B；点阵屏的显示链在菜单重做前为 508 B，新版面（PIN/ITEM/CHOICE 文本）未重测。换优化等级会改变各函数栈帧，换等级后必须重跑这一项；**2026-12-22 菜单重做后默认构建 RAM 只剩 456 B**，若实测水位偏高，把 `MENU_THREAD_STACK_SIZE` 提到 832 前需要先从别处腾出 RAM（例如收紧其它线程栈或裁剪工作副本）。


## 测量处理（`app_measure.c`）

测量线程的处理链：`sensor_read()` → `app_measure_update()`。模块**不建线程**、不访问总线。

- `app_measure.c` 链路：`sensor.c` 已减去 `zero_offset` 的压力 → **COE**（`round(p × coeff_x10000 / 10000)`）→ **oFS**（`+ offset`）→ **FIL** 一阶低通（Q16 定点，三档 `{0, 100, 500} ms`，Ts = `APP_MEASURE_PERIOD_MS = 100 ms`，LOW=直通）→ 夹到 ±`SENSOR_PRESSURE_MAX` → **ZrO** 接近 bSL/bSH（量程×`zero_suppress/10000`）时吸附端点 → **dAL** 超量程（`p > bSH + 量程/4` 或 `p < bSL - 量程/4`）→ **SHO 百分比**（`(p-bSL)/(bSH-bSL)×1000`，夹 0~1000，表示 0~100.0%）→ **Unt/dot** 显示换算（`app_measure_pressure_to_display()`，上限 99999、下限 `APP_MEASURE_UNIT_VALUE_MIN=-19999`）。滤波状态用 `int64_t` Q16，避免 99990 kPa × 65536 溢出 32 位。`app_measure_dot_limit()`/`app_measure_display_limits()` 供菜单与 485 动态约束 dot 和压力输入范围。
- `app_measure_t` 字段：`pressure`（最终 kPa，已含 COE/oFS/FIL/ZrO）、`value`（用户单位×小数位的显示整数）、`percent_permille`（0~1000）、`raw`、`decimals`、`valid`、`saturated`、`alarm`（dAL）。
- 重量换算（原 P9~P13、`display_mode`、`cylinder_*`、`elevator_accel_ratio`、`platform_weight`、`app_measure_pressure_to_weight()`、`app_log.c` 的 `W=`、`DISPLAY_UNIT_T`）已全部删除。
- `app_measure_last_weight`/重量快照不再存在；日志和 485 都只读压力/原始值/温度/百分比。
- 显示换算口径是工程约定（说明书未给出数值的 FIL/ZrO/dAL 阈值见 `app_measure.h` 文件头），改换算只动 `app_measure.c`。

## 传感器抽象层（`sensor.c` / `sensor_jhm1400.c`）

- 压力 ADC 后端固定为 JHM1400F（`rtconfig.h` 的 `DPS_SENSOR_JHM1400F=1`、原始值模式；`sensor.h` 对其它取值有 `#error`）。`SENSOR_DEFAULT_OPS` 指向 `sensor_jhm1400_ops`；CS1237 后端已随新硬件移除。
- `sensor_ops_t` 把具体 ADC 与业务隔开（`name/init/read_raw/set_gain`，`set_gain` 可为空）；`sensor_init(SENSOR_DEFAULT_OPS)` 绑定后端并初始化芯片，`sensor_read()` 返回原始值/压力（kPa）/`calibrated`/`saturated`。`sensor_ops_t.name` 用于启动日志（`sensor: jhm1400f ready`）。
- **PGA**：生产菜单 `PGA`（1~128）写入 `param->pga`；`sensor_read()` 在每次采样前比较 `param->pga` 与 `s_last_pga`，变化时调用后端 `set_gain()`（`jhm1400_set_gain()` 把目标增益映射到 GAIN1/2/3 最接近组合并写 AFE_CFG1），成功后才记录 `s_last_pga`，失败下次采样重试。这样仍只有测量线程访问 SPI1 总线。
- **单读者约定**：只有测量线程访问压力 ADC 总线。AdL~AdH、P97/P96 标定只读 `sensor_get_last_raw()` 维护的最近原始值快照（1 s 内有效），不要从菜单线程或其它线程直接调用 `jhm1400_*`，否则会与测量线程争用总线。
- 压力换算走曲面模型：模型有效时调用 `sensor_cal_eval()` 反解压力；模型无效或反解失败时读数无效（`calibrated=false`，显示 `----`）。`saturated` 表示超出标定范围或温度降级，供日志观察。
- 换算结果再减去 `param->zero_offset`（PV 清零/485 0x0020 写入的零点）后返回；`sensor_pressure_from_raw()` 本身不减零点，PV 清零采集用的就是未平移的值（`sensor_get_last_pressure()`）。
- 标定数据存在 `dps_param_t` 末尾，sensor 层不拥有存储；菜单线程与 485 线程通过 `param.c` 的互斥量/关中断保护写入，sensor 读取时关中断快照 15 个字段。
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

- **分工**：按键菜单 `app_menu.c`（生产菜单 `P96`）是第一个前端，485 上位机标定（`app_modbus.c` 标定寄存器）是第二个前端，两者调用同一组 `app_cal_*()`。本模块不建线程、不处理按键、不打印日志，前端根据返回码自己决定怎么提示。调用示例见 `app_cal.h` 文件头。P97 与 AdL~AdH 不走 `app_cal` 会话，直接用 `app_cal_acquire_*` 和 `sensor_cal_fit_single()`。
- **会话**：`app_cal_begin(owner, m, n)` 开启，同一时间只有一个前端能标定（`APP_CAL_ERR_BUSY`）；会话由 `owner`（`APP_CAL_OWNER_MENU` / `APP_CAL_OWNER_HOST`，新前端加自己的枚举值）独占，其它前端调用录入/收尾函数返回 `APP_CAL_ERR_STATE`。结束只有两条路径：`app_cal_commit()` 或 `app_cal_abort()`。**没有提交就离开的前端必须 `abort`**，否则会话一直占着，下一次 `begin` 只会返回 `ERR_BUSY`。
- **录入**（前端给数据）：`app_cal_set_pressure()`、`app_cal_set_temperature()`、`app_cal_capture(owner, pi, ti, raw)`。校验不通过时不录入、返回 `APP_CAL_ERR_DATA`，原因用 `app_cal_last_fail()` 读（`app_cal_fail_t`）。规则：
  - 温度点按下标递增录入，不能跳过或改写；与上一点间距 ≥ 5.0 ℃；第 3 点起差值方向与第 1、2 点相同（升温、降温采集都可）。
  - 已录入的相邻压力点严格递增，且都已设定压力值。
  - 所有温度行内相邻的已录入原始码方向一致（升、降都可，由第一对录入的点决定），跨度 ≥ `SENSOR_CAL_MIN_SPAN`。
- **设备自采**（非阻塞步进，前端在自己的周期循环里推进）：`app_cal_temp_capture_start/poll(owner, ti)` 等 GX1832 温度稳定后录入温度；`app_cal_point_capture_start/poll(owner, pi, ti)` 等原始码稳定后录入压力点（采样前先查压力是否递增）；`app_cal_acquire_start/poll()` 只取一个稳定值、不入网格，`app_cal_acquire_wait()` 是它的阻塞封装（P97 取样），`app_cal_acquire_cancel()` 取消独立采集（AdL~AdH 采点中途长按取消，避免 `acq_busy` 残留导致后续 `ERR_BUSY`）。稳定口径：原始码 5 个新样本极差 ≤ 5000 计数、超时 3 s；温度 10 个新样本极差 ≤ 1.0 ℃、超时 30 min。“新样本”只认采集开始之后更新的样本。采集步进是单实例，再启动返回 `APP_CAL_ERR_BUSY`。
- **收尾**：`app_cal_fit()` 只拟合不改参数（先整理温度行顺序，再 `sensor_cal_fit_auto()`），前端可以先看结果；`app_cal_commit(owner, &model)` 在 `param_stage_lock()` 暂存区写模型、清零点并 `param_stage_commit()`（Flash+回读成功才替换 RAM），无论成败都结束会话；失败时 RAM 保持旧参数。面板 P96 不走 commit：拟合后把模型写入菜单工作副本 `s_work`、`app_cal_abort()` 结束会话，随 `End=SAVE` 落盘；485 前端仍用 commit（立即提交 `*param_get()` 并落盘）。
- **并发约定**：除 `app_cal_acquire_wait()` 外都不阻塞，可在任意线程调用；`app_cal_fit()`（25~100 ms）和 `app_cal_commit()`（Flash 写 3~5 ms）必须在线程上下文。`param.c` 内部互斥量串行化菜单线程与 485 线程的参数提交。新增 `app_cal_active_owner()` / `app_cal_is_busy()` / `app_cal_menu_cal_acquire()` / `app_cal_set_menu_cal_active()`：面板 AdL~AdH/P97 不占 `app_cal` 会话（AdL 支持 2 点而 `APP_CAL_M_MIN=3`），但通过 `s_menu_cal_active` 与 `app_cal_begin()` 双向互斥（`app_cal_menu_cal_acquire()` 在关中断临界区内检查并置位，避免与 485 线程同时成功）；`app_cal_begin()` 在 `s_cal.active || s_menu_cal_active` 时返回 `ERR_BUSY` 且不置活动位。485 写标定相关参数（0x0019、0x0030~0x0037、COE）、零点动作与恢复出厂在标定进行中按动作规则拒绝（异常 04）；485 恢复出厂若主机标定会话未结束会先 abort，面板标定占用则拒绝。
- **资源**：静态会话体约 390 B（`sensor_cal_grid_t` 296 B + 稳定窗口 40 B）。`DPS_USING_SENSOR_FIT=0` 时整个模块编译为空。
- **自检**：`DPS_USING_CAL_SELFTEST=1` 时 `app_cal_selftest()` 按上位机前端的用法走一遍接口（显式给温度和原始码：会话锁与所有者、温度间距/次序、未录满不能拟合、原始码方向/跨度、压力递增、降序温度行整理、拟合反解、放弃），不提交、不写 Flash，输出 `cal api: PASS/FAIL`。

## 多点/温度补偿标定（`sensor_cal.c`）

- **位置**：整套算法在 `App/User/sensor_cal.c` + `App/User/sensor_cal.h`，不依赖 RT-Thread、不访问总线、不读写 Flash；`sensor.c` 只做编译期选择、参数快照和零点减法。
- **开关**：`rtconfig.h` 的 `DPS_USING_SENSOR_FIT` 固定为 1（曲面模型 + P97 单温度多点拟合 + P96 温度补偿标定）；0 会触发 `sensor.h` 的 `#error`。`DPS_USING_CAL_SELFTEST=1` 时启动跑合成数据自检（`sensor_cal_selftest()` 和 `app_cal_selftest()`），要求同时 `DPS_USING_LOG=0`（自检用的 896 B main 栈与自检网格仍按最保守配置保留，`sensor_cal.c` 有 `#error` 保护）。
- **模型**：`u = ΣΣ c[a][b]·p̂^a·t̂^b`，p、t 归一化到 [-1,1]；m=2~3、n=1~3。第一阶段逐温度拟合 u(p)，第二阶段逐系数拟合 k_a(t)；运行期只做 `k_a(t)` + 牛顿反解，不再拟合。
- **校验**：点数/网格/单调坐标/正规方程主元/`du/dp` 同号/回代误差 ≤ 0.5% 量程（`SENSOR_CAL_MAX_ERROR_PERMILLE`），任一失败不覆盖旧模型。
- **耗时实测**（48 MHz 软浮点，5×4 网格）：单次 3×3 拟合含校验约 3～5 ms；`sensor_cal_fit_auto()` 四组阶次约 37～38 ms；`sensor_cal_fit_single()`（P97 用）同量级。8×7 网格按样本数推算约 10 ms / 100 ms。运行期反解约 30～80 µs。自检构建打印 `cal bench: fit33 x5=... ms, auto=... ms` 和 `cal single: ...`。
- **标定入口**：FIT=1 时有三个。生产菜单 `AdL~AdH` 与 `P97` 做单温度多点标定（`sensor_cal_fit_single()` → `sensor_cal_model_store(&s_work, &model)`，不经过 `app_cal`，结果等 `End=SAVE` 落盘）；M×N 温度补偿标定走 `app_cal` 接口层（见上一节），按键前端是生产菜单 `P96`（结果写 `s_work`，等 `End=SAVE`），485 前端是 `app_modbus.c` 的标定寄存器块（`app_cal_commit()` 立即写参数并落盘）。三者共用模型字段，后做的覆盖先做的；成功拟合都会清 `zero_offset` 与零点备份有效位。
- **延迟拟合**：`app_cal_fit_request()` / `app_cal_service()` / `app_cal_fit_result()` 是给 485 线程用的三件套——拟合请求只是置标志，真正执行在菜单线程（`app_cal_service()`，每 10 ms 调一次），因为 `sensor_cal_fit_auto()` 的调用链约 500~604 B，放不进 485 线程的 448 B 栈。P96 仍直接调 `app_cal_fit()`。
- **P97 阶次选择**：`sensor_cal_fit_single()` 从高到低试，≥3 点时先拟合 m=3，通过校验即采用，不通过再退回 m=2（只有 2 点时只能取直线）。不取“第一个达标的低阶”：LS 直线把抛物线残差平分（两端 +NL/2、中点 −NL/2），非线性 ≤ 约 1% 量程时直线也能通过 0.5% 校验，中段会留下最大 0.5% 量程的残差。`sensor_cal_fit_auto()`（M×N，由 `app_cal_fit()` 调用）同样高阶优先：按 (3,3)→(3,2)→(2,3)→(2,2) 尝试（受点数约束；有 2 个以上温度点时不考虑 n=1），取第一个达标模型；全部候选都没过单调性检查时最大误差输出 -1。`tools/cal_surface_ref.py` 的 `fit_auto()` 顺序与固件一致。
- **网格**：`sensor_cal_grid_reset()` 的压力/温度数组可为 NULL（先建空网格，随后逐点写入，`app_cal` 用这种方式）；`sensor_cal_grid_sort_temperature()` 在温度点按降温次序采集时翻转行序（幂等），`sensor_cal_fit()` 本身要求 `t[]` 严格递增。
- **温度越界**：`sensor_cal_eval()` 在 n>1 且 |t̂|>1 时把 t̂ 限幅到端点——按最近端点温度的曲线换算，不沿温度多项式外推（二次项在范围外容易发散），并置 `extrapolated`。
- **菜单栈**：AdL~AdH、P97/P96 的拟合都在菜单线程执行。FIT=1 时 `MENU_THREAD_STACK_SIZE=768`（FIT=0 为 512，容纳 `app_menu_view → display_screen_show` 绘制链）；2026-12-22 菜单重做后 callgraph 实测最深 652 B（`menu_thread_entry → app_menu_service → menu_update_state → menu_tcal_poll → menu_tcal_finish → app_cal_fit → sensor_cal_fit_auto → …`），加 64 B 后余 52 B，仍是全部线程里最紧的。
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
- **运行期 PGA（生产菜单 `PGA`）**：`jhm1400_set_gain(pga, timeout)` 在 AFE_CFG1（0xEB）的 GAIN1/GAIN2/GAIN3 组合中枚举 4×4×8=128 档，选乘积最接近目标值 `pga` 的组合（GAIN1 ×10={20,50,133,400}、GAIN2 ×10={20,30,50,70}、GAIN3 ×10={11..18}），保留 AFE_CFG1 其它位后写回并等 ready；由 `sensor_read()` 在参数变化时调用（测量线程唯一 SPI 读者）。`JHM1400_AFE_CFG_WRITE=0` 或校准模式下该接口为空操作（返回成功）。默认 `PGA=80` 对应现有 `0x261A` 配置的近似总增益。
- 等待用 `rt_thread_mdelay(1)` + `rt_tick_get()` 截止时间；SPI 单字节收发是硬件决定的有界短等待。`jhm1400_init()` 末尾按 `JHM1400_PREHEAT_SAMPLES` 丢弃首帧。status=0xFF 视为 MISO 浮空/器件无响应，直接返回通信错误。
- 不做额外滑窗滤波：OSR=128 噪声很小，`app_measure` 的 FIL 低通与 `app_cal` 的 5 样本稳定判定已覆盖。
- 器件资料：`../DOC/JHM1400F_SDK/JHM1400F_Datasheet.md`、`JHM1400F_例程使用说明.md` 与两个硬件 SPI 例程。

## 控制台 / RTT 门控

`App/Include/rtconfig.h` 中的 `DPS_USING_RTT` 是唯一开关：

- `0` —— RTT 整体编译剔除；`rt_kprintf` 格式化后丢弃；镜像最小。
- `1` —— 系统日志、调试输出、HardFault 现场全部走 **RTT 通道 0**，用 J-Link RTT Viewer 或同类工具读取。需要接 J-Link。**当前 rtconfig.h 配置为 1**。

应用代码必须包含 `App/Include/dps_rtt.h`（它按相对路径引入 `SEGGER_RTT.h`，因而在 MDK 和 EIDE 下都不依赖 include path 配置）。**不要**直接 `#include "SEGGER_RTT.h"`。

RTT 缓冲在 `App/Middle/segger-rtt/Config/SEGGER_RTT_Conf.h`：上行 256→**128**、下行 64→**16**（6 KB SRAM 裁剪）。单次 `rt_kprintf` 最长 `RT_CONSOLEBUF_SIZE-1 = 95` 字符，128 仍能整行写入（RTT 是 `NO_BLOCK_SKIP`，大于剩余空间的整次写入会被整段丢弃，所以上行不能再降到 64）；主机长时间不读时 SEGGER RTT 会整段丢弃而不是截断半行。下行只用来收 `log on/off`（≤15 字符，16 B 足够）。

## 日志服务（`app_log.c`）

日志服务只负责**周期性状态快照**，不接管事件日志：菜单操作（`app_menu.c`）仍直接 `rt_kprintf`。**不单独建线程**：菜单线程每轮（10 ms）调用 `app_log_service()`，服务内部按 `rt_tick_get()` 每 `APP_LOG_PERIOD_MS`（当前 500 ms，2 Hz；用于观察原始码）打印一行（典型 ≤ 70 字符；`RT_CONSOLEBUF_SIZE`=96，极端大数值可能被截断）：

```
L <秒>s P=<压力> r=<原始值> c=<标定有效> s=<饱和> T=<温度>
```

采样无效时 `P=---- r=... c=0`。`P` 是 `app_measure` 处理后的压力（经 COE/oFS/FIL/ZrO，内部 kPa 换算为 0.01 MPa，允许负值）；`r` 是 JHM1400F 的原始码（完整 24 位）；`T` 是 GX1832 温度（0.1 °C，如 `25.3`/`-5.0`，无效时 `--`）。重量快照与 `W=` 字段已随重量换算一起删除。数据经 `app_measure_snapshot()` 和 `sensor_get_temperature()` 快照，日志服务不访问 SPI1/单总线。

**两层开关**：

| 开关 | 位置 | 行为 |
|---|---|---|
| `DPS_USING_LOG` | `rtconfig.h` | 0 = 整个模块条件编译剔除（静态缓冲、命令解析、状态行都不编译），`app_log_*` 退化为空实现；1（当前配置）= 编译进镜像 |
| `DPS_USING_RTT` | `rtconfig.h` | 必须同时为 1 才真正轮询/打印（没有控制台就没有日志）；为 0 时模块编译为空，菜单中的调用点也被 `#if` 剔除 |
| 运行期 | `app_log_set_enabled()` 或 RTT 下行命令 | `log on` / `log off`，关闭后服务仍在菜单线程里持续轮询命令 |

- 关闭时服务**不退出**（它本来就没有自己的线程）：只跳过状态行，保留命令轮询，否则再也收不到 `log on`。轮询是一次 `SEGGER_RTT_HasKey()`，开销可忽略。
- 命令按行解析（`\r`/`\n` 结束），最长 15 字符；`log` 或 `help` 打印当前状态与可用命令。
- 资源：不占线程栈/TCB；只有 16 B 命令缓冲 + 4 B 节拍 + 开关变量。状态行链最深 332 B（`app_log_report → rt_snprintf`），小于菜单线程的最深调用链（当前 652 B），菜单栈不需要加大。合入前日志线程的 448 B 栈 + 120 B TCB 已省掉（约 568 B）。
- 已验证的宏组合：`(RTT,LOG)` = (1,1) 默认、`(1,0)`、`(0,1)` 均可编译；`FIT=0 + RS485=0` 组合也验证过。

## Bootloader 与上位机（`Bootloader/`、`host/`，RS485 有线升级）

单槽方案：Flash 只存一套应用镜像，Bootloader 只负责 RS485 有线刷固件；分区表唯一来源 `Bootloader/Include/bl_layout.h`（带编译期自检），完整协议/流程/示例帧见 `Bootloader/README.md`：

| 区域 | 地址 | 大小 | 说明 |
|---|---|---|---|
| Bootloader 代码 | `0x08000000`–`0x08001DFF` | 7.5 KB | `Bootloader/MDK/2088BL.uvprojx`，IROM `0x1E00` |
| 启动记录 | `0x08001E00`–`0x08001FFF` | 512 B | `bl_record_t`：magic / length / crc32 / check |
| 应用 | `0x08002000`–`0x0800FBFF` | 55 KB | IROM 起始 `0x08002000`、大小 `0xDC00`（`2088.uvprojx`/`2088_ST7567.uvprojx` 的 `<Cpu>`/`IROM`/`OCR_RVCT4` 与两份 `eide.yml`） |
| 参数 A/B | `0x0800FC00`–`0x0800FFFF` | 1 KB | `param.c`，地址不变 |

- **入口**（`Bootloader/Source/main.c`）：① 上电同时按住 **KEY2 + KEY3**；② 应用运行时写 Modbus 动作寄存器 **0x0022**（值 `0x5AA5`，`App/User/app_modbus.c` 的 `MB_SRC_ACT_BOOTLOADER`）：应用往 RAM 握手字 `0x200017F8` 写 `BL_HANDSHAKE_MAGIC`（`0x5AA5C0DE`）+反码，等本帧应答发完后 `NVIC_SystemReset()`；Bootloader 见“软件复位标志 + 魔数”进入升级模式（读后总是清零）；③ 都没有时 `bl_boot_check()` 校验启动记录（CRC32 + 向量表），通过则跳转 `APP_BASE`，否则留在升级模式。跳转前把 WRP bit0 清 0（保护 `0x08000000` 起 8 KB）。应用工程 IRAM 已缩到 `0x17F8`，把 6 KB RAM 最后 8 字节留给握手区。仅经 485 指令进入时：60 s 内没有非 PING 的 CRC 正确帧且镜像仍有效 → 自动软复位回应用；按键入口与镜像失效时不回退。
- **提交点**：升级过程（BEGIN/DATA）不改记录；END 重算整片 CRC32 并检查向量表，全部通过才写启动记录。提交前掉电 → 上电校验失败停在升级模式。启动记录页整页空白且向量表合理时做“首次烧录采纳”（按应用区最后非空页写记录）。
- **协议**：自定义帧 `AA 55 | CMD | SEQ | LEN(2) | PAYLOAD | CRC16(2)`（小端，CRC16 覆盖 CMD..PAYLOAD），协议 v3（DATA 128 B 密文/块、ChaCha20、必须按序；CH340 适配器长帧会插字节所以限 128）；命令 PING=1 / BEGIN=2 / DATA=3 / END=4 / REBOOT=5；RS485 8N1、固定 115200（`BL_UART_BAUD`）。
- **上位机**：`host/`（Tauri 2 + Vue 3，`host/README.md`；`npm install && npm run tauri build`，Rust 侧 `cargo test`），只接受 `.enc` 升级包；命令行 `python tools/bl_flash.py --port COM5 flash <固件>`（`.enc` 直传，`.hex`/`.bin` 明文需基址 `0x08002000`），另有 `--ping` / `--reboot` / `--key`；`python tools/modbus_test.py --port COM5 [--baud 9600] --bootloader` 写 0x0022=0x5AA5 让设备复位进入升级模式（`--reset` 写 0x0023 软复位）。一键发布：`python tools/build_release.py` 或双击 `build_release.bat`（`--uv4` 或环境变量 `UV4EXE` 指定 UV4.exe，默认 `D:\Keil_v5\UV4\UV4.exe`）。
- **烧录注意**：Keil 保持 “Erase Sectors”；整片擦除会清掉 Bootloader/启动记录/参数。改了应用后用 J-Link 直接下载新应用：旧启动记录 CRC 不符 → 上电停在升级模式，用 `bl_flash.py` 刷一遍即可（`END` 重写记录），或整片擦除后先烧 Bootloader 再烧应用。新板首次烧录顺序：先用 J-Link 烧 `2088BL.hex`，再烧 `2088.hex`。
- **组成**：Bootloader 复用 `App/BSP/common.c`（系统时钟、IWDG）和 `App/Include/dps_board.h`（引脚）；不使用 RT-Thread/RTT，`bl_sys.c` 用 SysTick 1 ms 做时基（`SysTick_Handler` 覆盖 startup.s 弱定义），跳转前关闭；升级时段码屏不驱动（无显示），`main()` 最先前 `iwdg_init()`，升级模式主循环每轮喂狗。STDLib 只登记 `std.c`/`std_flash.c`/`std_gpio.c`/`std_rcc.c`/`std_uart.c` 与 `std_pmu.c`（`std_pmu.c` 仅用于满足 `common.c` 里本地新增的 `pvd_init()` 的链接符号；`--split_sections` 会把未引用的 `pvd_init`/`std_pmu_*` 全部移除）。`-O3` 下 Code=4948、RO=300、RW=24、ZI=1176（ROM 5272 B，IROM 上限 `0x1E00`）。Bootloader 只有 Keil 工程 `Bootloader/MDK/2088BL.uvprojx`，没有 EIDE 工程；新增源文件只登记该工程。

## RS485 / Modbus RTU 从站（`bsp_rs485.c` / `app_modbus.c`）

- **物理层**：UART2（PA9=TX / PA10=RX，AF2，APB1，PCLK 48 MHz），PA8 控制 U5 的 DE 与 /RE（高=发送）。两个模块分工明确：`bsp_rs485.c` 只搬字节 + 管方向/波特率/校验位（`bsp_rs485_set_baud()`、`bsp_rs485_set_parity()`），`app_modbus.c` 判帧、CRC、功能码、寄存器表、参数落盘与 485 标定前端。`bsp_rs485_set_parity()` 关 UE 后同时改 CR1 校验位与字长：无校验用 8 位字长，EVEN/ODD 用 9 位字长（按常见兼容 USART `WL` 含校验位口径，8 数据位+校验位 = 9 位）；CIU32 资料无寄存器级 WL 说明，**需上板用真实 8E1/8O1 主站实测确认**。
- **接收**：`UART2_IRQHandler`（`interrupts.c`）→ `bsp_rs485_rx_isr()`：读 DR 压入 64 B 环形缓冲、记录 `rt_tick_get()`、清 ORE/FE/NOISE/PE 并计数。**ISR 不调用任何 RT-Thread API**（没有信号量、没有 `rt_interrupt_enter`），线程自己 1~5 ms 轮询。
- **判帧**：485 线程看到缓冲里有字节后，等“最后一个字节后静默 ≥3.5 字符”再取帧：`s_gap_ticks = ceil(3500 × 字符位数 / 波特率)`（无校验 10 位、EVEN/ODD 11 位；9600 下约 4/5 ms，115200 下 1 ms）。帧长上限 64 B，超长/溢出只丢帧并限流打日志。
- **发送**：`bsp_rs485_send()`：清 TC → 先清接收环 → DE 高 → 逐字节等 TXE → 全部写完**等 TC** → DE 拉低。不能等 TXE 就拉低，否则最后一个字节被截断。发送阻塞约等于帧传输时间（9600 下 10 字节约 10 ms），只在 485 线程里调用。
- **协议**（沿用 MiGan 从站的做法）：FC03/04 读、FC06 写单个、FC16 写多个；坏 CRC 与地址不符静默丢弃；广播只写不应答；读未映射填 0、写未映射异常 02、数量/值越界异常 03、设备侧失败（未标定/采样过期/落盘失败/标定忙）异常 04。**参数写入事务式**：FC06 在 `param_stage_lock/commit` 中校验（`modbus_param_finalize` → `param_normalize` + `param_validate`）并落盘成功才生效；FC16 全部参数整帧提交一次（一帧只落盘一次），任一失败整帧不生效；**FC16 含动作寄存器（0x0020/0x0021/0x0022/0x0023/0x0200/0x0203/0x0209）整帧异常 03**，动作只允许 FC06。校验新增：显式 dot 超过动态上限、dPL=dPH、bSL=bSH 等异常 03；标定进行中写标定相关参数返回异常 04。`dPL/dPH` 同帧未显式写 `bSL/bSH` 时自动跟随；写 `LIn/dPL/dPH` 自动 `param_recalc_cal_points()`。
- **寄存器表是草案 v0**：地址/语义集中在 `app_modbus.c` 的 `s_regs[]`，文档在 `../DOC/Modbus寄存器表_2088_草案.md`（正式协议到了只改表 + 文档，引擎不动）。实时信息 0x0000~0x0007（压力/原始码/温度/模型；0x0003 重量与 0x0008 报警事件已删除未映射）；普通/高级参数 0x0015~0x001F（Adr/bot/Pty/FIL/零点/Unt/dot/SHO/dAL/COE/LAg）；生产参数 0x0030~0x0039（oFS/dPL/dPH/bSL/bSH/PGA/LIn/ZrO/工厂 Unt/dot；LIn 只接受 2/3/5）；动作 0x0020 零点清零、0x0021 恢复出厂、0x0022 进入 Bootloader（写 RAM 握手字后软复位）、0x0023 软复位（确认值 0x5AA5）；485 标定块 0x0200~0x0209。**协议单位保持 0.01 MPa，固件内部是 kPa：** 0x0002 压力、0x0019 零点、0x0030~0x0034 压力类参数、0x0209 标定压力都在读写边界用 `modbus_kpa_to_centi_mpa()` / `modbus_centi_mpa_to_kpa()` 换算（×10 / ÷10，四舍五入）；Unt/dot 只影响面板显示，0x0002 实时压力仍固定 0.01 MPa。
- **从站地址/波特率/校验复用 Adr/bot/Pty**：`slave_addr` 1~247，`baud_code` 0=1200 / 1=2400 / 2=4800 / 3=9600 / 4=19200 / 5=38400 / 6=57600 / 7=115200，`parity` 0=NONE / 1=EVEN / 2=ODD（8 数据位 + 1 停止位）。非法值回落 1 / 9600 / 无校验。写这三项的应答**先用旧配置发完**，下一轮循环再由 `modbus_sync_config()` 切换（换波特率/校验时主站要自行换挡）。
- **LAg 字节序**：`endianness=1` 时只对实时/测量寄存器 0x0002/0x0004/0x0005/0x0006 的 16 位读值做字节交换；参数与标定寄存器保持大端。
- **并发**：菜单线程与 485 线程都写参数，`param.c` 内部 `s_param_lock` 串行化；485 写/动作与 `app_cal_commit()` 都通过暂存区事务提交，失败不改 RAM；菜单 `End=SAVE` 用 `param_commit_checked()` 序号校验，编辑期间 485/标定改过参数则冲突不覆盖。`485` 写 `Adr/bot/Pty` 应答仍用旧配置发完再切换。
- **485 标定前端（设备自采）**：用 `APP_CAL_OWNER_HOST`。写 0x0200 开/关会话，0x0209 设压力点，0x0203=10/11 启温度点/压力点采集（设备自己等稳定后录入），0x0203=12 拟合、=13 提交；进度读 0x0206~0x0208。**拟合不在 485 线程执行**：`app_cal_fit_request()` 置请求，菜单线程每轮调 `app_cal_service()` 跑 `app_cal_fit()`（深度约 600 B，485 线程栈放不下），485 线程轮询 `app_cal_fit_result()`；提交（`app_cal_commit()`，含落盘）在 485 线程完成。会话互斥：面板 P96/485 同时开始标定时另一侧 `app_cal_begin()` 返回 `ERR_BUSY`（异常 04）。
- **零点清零**用 `sensor_get_last_pressure()`（测量线程维护的“未减零点压力”快照），在 `param_stage_lock()` 暂存区备份旧零点到 `zero_offset_backup` 并置 `zero_backup_valid=1`，再提交 `zero_offset`（失败 RAM 不变），成功后 `app_measure_reset()`；485 线程不跑曲面反解的浮点链；重量快照已删除。标定进行中（`app_cal_is_busy()`）0x0020 返回异常 04。恢复出厂 0x0021：485 标定会话活动时先 `app_cal_abort(OWNER_HOST)`；面板标定占用时拒绝（04）；成功后 `app_measure_reset()`。
- **开关/自检**：`rtconfig.h` 的 `DPS_USING_RS485`（默认 1；为 0 时模块编译为空、不建线程，但仍要求 `DPS_USING_SENSOR_FIT=1`，否则 `app_modbus.c` 用 `#error` 拦截）。`DPS_MODBUS_SELFTEST=1` 时启动向 `app_modbus_handle()` 灌合成帧（读版本、未映射填 0、越界写、广播、FC16 整段拒绝、FC16 含动作拒绝、坏 CRC、地址不符、标定 begin/abort/未录满拟合），输出 `modbus selftest: PASS/FAIL`（当前越界写用例在 0x001B dot 写 5）。
- **PC 工具**：`python tools/modbus_test.py --port COMx [--parity N|E|O] [--scan|--cal|--bootloader|--reset]`，另有 `--crc "01 03 00 00 00 01"` 补 CRC；冒烟测试读实时/参数并回读 `dot`，扫描覆盖 8 档波特率（`--parity` 也传给扫描）。`--bootloader` 写 0x0022=0x5AA5（应答后应用软复位进 Bootloader），`--reset` 写 0x0023=0x5AA5（软复位回应用）。

## 源码布局与职责

- `App/User/` —— 应用层与具体芯片无关的业务逻辑：`main.c`（入口、复位原因、初始化顺序；测量/菜单/485 三个线程的入口、栈、TCB、优先级和启动都在这里）、`app_modbus.c`（Modbus RTU 从站：CRC、功能码、寄存器表、485 标定前端；线程调度在 `main.c`）、`display.c`（显示服务/ops 分发）、`sensor.c`（传感器抽象层、曲面模型换算、零点减法、PGA 变化下发、最近原始值/未减零点压力快照）、`sensor_temp.c`（GX1832 非阻塞采集与 IIR）、`sensor_cal.c`（多点/温度补偿：两阶段最小二乘、在线牛顿反解、单调性/精度校验、合成数据自检）、`app_cal.c`（标定接口层 + 延迟拟合三件套 + 独立采集取消）、`param.c`（参数默认值、Flash 持久化 192 B 记录、落盘互斥量）、`app_menu.c`（BS-9Y 三级菜单服务 + 工作副本 + AdL~AdH/P96/P97 前端）、`app_menu_view.c`（页面模型：菜单状态 → 屏幕无关的 `display_screen_t`）、`app_measure.c`（COE/oFS/FIL/ZrO/dAL/SHO 与 Unt/dot 显示换算）、`app_log.c`（日志服务与编译期/运行期开关，运行在菜单线程）；接口头文件与对应实现放在同一目录。
- `App/BSP/` —— 板级支持、具体器件驱动与厂商标准库：`board.c`（RT-Thread 板级移植：SysTick、`rt_hw_board_init`、`rt_hw_us_delay`、控制台输出）、`common.c`（系统时钟、IWDG、PVD 初始化）、`interrupts.c`（NMI/SVC、`UART2_IRQHandler`、强定义的 HardFault）、`bsp_key.c`（KEY1~KEY3 消抖）、`bsp_rs485.c`（RS485：UART2 初始化/波特率/校验位、DE 方向时序、接收环形缓冲与 ISR、半双工发送）、`ht1620.c`（HT1620 四线位操作与显示 RAM 写入）、`display_lcm59020.c`（屏幕 A 段码后端：段表 + 段码排版，D1~D8/通用 D1~D5、提示区 D6~D8）、`display_st7567.c`（屏幕 B 点阵后端，已登记、未启用）、`gx1832.c`（GX1832 单总线时序/CRC）、`jhm1400.c`（JHM1400F 硬件 SPI1：命令帧、状态轮询、0xAD/0xAC 读数、运行期 PGA 写 AFE_CFG1）、`sensor_jhm1400.c`（JHM1400F 后端适配）；头文件与实现同目录。`display_st7567.c` 已登记，仅在 `DPS_DISPLAY_PANEL=1` 时参与编译。
- `App/Include/` —— 跨层配置：`rtconfig.h`（内核配置与项目功能开关）、`dps_board.h`（引脚唯一来源）、`dps_rtt.h`（RTT 封装）。
- `App/Legacy/` —— 已不参与构建的历史文件 `tm1622b.*`、`cs1237.*`、`sensor_cs1237.*`，不登记到工程。
- `App/BSP/STDLib/` —— 厂商 STD 库（16 个 `std_*.c` 加 `std.c`，共 17 个源文件全部编入，链接器丢弃未引用函数），含 `Include/` 与 `Source/`；是 `../CIU32F032_STDLib_V1.0.1/Drivers/Lib/` 的副本，升级时从上游同步并保持工程登记一致
- `App/Middle/rtthread-nano/` —— RT-Thread Nano 源码子集；**只有工程文件里列出的文件会被编译**（不是整棵树）
- `App/Middle/segger-rtt/` —— SEGGER RTT v6.73b
- `Drivers/CMSIS/` —— CMSIS 内核与器件文件，以及 `system.c`；是 `../CIU32F032_STDLib_V1.0.1/Drivers/CMSIS/` 的副本
- `Bootloader/` —— RS485 有线升级 Bootloader（独立 Keil 工程 `Bootloader/MDK/2088BL.uvprojx`，无 RT-Thread）：`Include/bl_layout.h`（分区与握手字唯一来源）、`bl_flash.c`（页擦写/CRC32/启动记录/首次烧录采纳/WRP）、`bl_proto.c`（帧协议 v3 与升级状态机）、`bl_uart.c`（RS485 轮询收发）、`bl_sys.c`（SysTick 1 ms）、`chacha20.c`（镜像加密）、`main.c`（入口判定与跳转）、`README.md`（完整协议/流程/示例帧）；复用 `App/BSP/common.c` 与 `App/Include/dps_board.h`
- `host/` —— Tauri 2 + Vue 3 上位机升级工具（RS485 固件升级，仅接受 `.enc` 升级包；`host/README.md`），与 `tools/bl_flash.py` 实现同一套协议；不参与固件构建
- `eide/` —— 仓库跟踪的 EIDE 工程、随仓库携带的器件包（`.pack/`、`.cmsis/`）、VS Code 工作区与任务；`App/MDK/` 下另有一份同构的 EIDE 工程（`App/MDK/.eide/eide.yml`，已随仓库跟踪，产物 `App/MDK/build/`，见“构建与烧录”）
- `tools/` —— PC 端工具与参考/校验脚本：`bl_flash.py`（Bootloader 命令行刷写 / 自检 / 协议实现，Python 3 + pyserial）、`build_release.py`（一键全量编译 BL+应用并生成 `release/` 发布包，含 `.enc` 加密升级包；`build_release.bat` 为其 Windows 包装）、`cal_surface_ref.py`（曲面标定合成数据自检 / CSV 拟合，可读板端 `cal: p,t,u` 行）、`lcd_map_check.py`（`display_lcm59020.c` 段码表与排布说明逐格比对）、`modbus_test.py`（485 冒烟测试 / 地址波特率扫描 / 485 标定流程 / `--bootloader` 进升级模式 / `--reset` 软复位 / 补 CRC；寄存器地址已更新到新表，扫描覆盖 8 档波特率）、`ui_design/`（屏幕 B 的 128×64 版面 mockup 与生成脚本 `render_mockups.py`，需 Pillow）；不参与固件构建
- `App/MDK/startup.s` —— 两套构建系统共用；`Stack_Size = 0x200`（512 B，MSP，仅供中断/异常使用），`Heap_Size = 0`

## 扩展固件时的约定

- **外设资料**：任何外设实现前，先按上文查数据手册、用户手册和 SDK 示例；不要凭记忆写寄存器，也不要照搬其它 MCU 的代码。
- **新外设**：板级引脚加到 `dps_board.h`；初始化写 `xxx_init()`（通用外设在 `common.c`，板级在 `bsp_xxx.c`），在 `main()` 里按依赖顺序调用；NVIC 优先级与使能放在 `main()` 中、开中断之前。
- **中断服务程序**：在 `interrupts.c` 实现，在 `interrupts.h` 声明。
- **绝不定义** `PendSV_Handler`、`SysTick_Handler`、`HardFault_Handler` —— 它们分别由 `App/Middle/rtthread-nano/.../context_rvds.S` 与 `App/BSP/board.c` 提供，重复定义是链接错误。
- **不要关闭** `RT_USING_LIBC`（armcc 下 `rtthread.h` 的 `va_list` 依赖它）和 `RT_USING_IDLE_HOOK`（`rt_thread_idle_sethook` 的声明来源，喂狗依赖它）。
- **IPC 只启用互斥量**（`RT_USING_MUTEX`；信号量/事件/邮箱/消息队列都已关闭，`_object_container` 3 项共 48 B）。`App/Middle/rtthread-nano/rt-thread/src/ipc.c` **已登记**在两套工程文件里，不要再加第二次。以后启用新类型时打开 `rtconfig.h` 里对应的 `RT_USING_*` 宏（注意 `cs1237.c` 用到信号量，它目前不参与编译）。无堆模式下只能用静态对象（`rt_mutex_init` 等），`*_create`/`*_delete` 不可用。
- **体积优化优先级**：优先删业务层的冗余（旧布局兼容、重复路径、重复表），不要靠覆盖内核 `rt_vsnprintf`/`print_number` 来省 Flash；2026-12-07 的 4.2 KB 精简（ROM 49344→45080）即按此原则完成。优化等级三处（Keil `<Optim>`、两份 EIDE 工程）统一固定为 `-O3`，改它要同时改三处并重测体积与线程栈。
- **代码风格**：`.clang-format` 位于 `eide/`（`App/MDK/` 下有相同副本）—— Microsoft 基础风格，4 空格缩进，不用 Tab，不限列宽，Linux 大括号风格，case 标签缩进，连续赋值对齐。沿用现有的分节注释风格（`/*---- includes ----*/`、Doxygen `@brief/@param/@retval/@note` 文件头）。如本机装有 clang-format，可执行 `clang-format --style=file:eide/.clang-format -i App/User/*.c App/User/*.h App/BSP/*.c App/BSP/*.h`（未纳入构建流程）。

## 硬件 / 调试备注

- 调试器为 J-Link，在 `2088.uvoptx` 中选中 `Segger\JL2CM3.dll`；该文件带有探针序列号（`-U<serial>`）。换探针时在 Keil 的 Options → Debug → Settings 里重新选一次。
- J-Link Commander 的 `connect`/`loadfile` 会复位目标且常常留下 halt；此后如果 RS485/串口无输出，先执行 `r` 再 `g`。
- Keil 下载只擦除被编程的扇区，参数页会保留；要清参数需整片擦除。
- 原理图核查项（2026-12-07 新图）：① 主控板 U6/R23/C15 的供电已按 17:12 修订并入 `VCC_3.3V`（原 `VCC_3V3` 悬空问题关闭）；② 显示板 SEG 接线已按 12-07 修订改为芯片 SEG0~27 连续驱动玻璃 SEG1~28（SEG9 断档消除），软件段表已同步（见“显示层”一节）；两板网络名尚未统一（显示板 `TM1620_*`、主控板 `TM1622B_*`）；③ 显示板已换 HT1620（1/3 Bias + 4 COM、电荷泵 VEE=-VDD/2、32.768 kHz 晶振），玻璃 32 脚全部接线，旧 TM1622B 的 Duty/Bias 与 VOP 不足问题消除；④ 按键映射已确认：M=KEY1、S=KEY2、Z=KEY3（`app_menu.h` 三行宏）；⑤ JHM1400F 上板核对 SPI 模式与 OTP 的 CPOL/CPHA（默认 0/0）、CSB/SCK/SDI/SDO 与 PA4~PA7 一一对应；⑥ RS485 的 DE 与 /RE 并接，发送结束必须及时拉低 PA8。U4 丝印型号（CIU32F032K8Tx vs CIU32F646K8T7）仍待核实。
