# Digital Pressure Switch 固件工程（CIU32F032x8 + RT-Thread Nano）

Digital Pressure Switch 项目的起始工程：包含 RT-Thread Nano 内核移植层、系统时钟/独立看门狗、
SysTick 节拍、SEGGER RTT 控制台和 HardFault 打印，并带一个静态线程示例。
已包含板级 I/O（继电器/按键/数码管）、HX710B 采集与传感器抽象层（三点标定压力换算）、
P1～P18 参数存储与设置菜单，以及测量处理与检测/报警业务层（P17 滤波、P9 压力/重量换算、
E.1～E.5、P18 继电器、指示灯）和日志线程；**尚未包含** Modbus/RS485 等
产品业务代码，从这里开始增量开发。

硬件接线、MCU 全引脚分配、外部接口和图纸核查项见 [硬件连接说明](../DOC/硬件连接说明.md)。

依据产品说明书整理的功能、P1～P18 参数、E.1～E.5 报警及待确认项见 [产品需求说明](../DOC/产品需求说明.md)。

## 目录结构

```
Template/                        工程根（当前目录）
├── App/
│   ├── Include/                 rtconfig.h、dps_board.h（引脚唯一来源）、dps_rtt.h、
│   │                            common.h、main.h、interrupts.h、bsp_*.h、hx710b.h、
│   │                            sensor.h（传感器抽象层）、param.h、app_menu.h、
│   │                            app_measure.h（滤波/换算）、app_alarm.h（检测/报警）、app_log.h
│   ├── Source/                  main.c（入口+测量线程）、board.c（RT-Thread 板级移植）、
│   │                            common.c（时钟/看门狗）、interrupts.c（NMI/SVC/HardFault）、
│   │                            bsp_gpio.c / bsp_key.c / bsp_seg.c、hx710b.c、
│   │                            sensor.c / sensor_hx710b.c、param.c、app_menu.c、
│   │                            app_measure.c、app_alarm.c、app_log.c
│   └── MDK/                     DigitalPressureSwitch.uvprojx / .uvoptx / startup.s / JLinkSettings.ini
├── Drivers/                     厂商 STD 库 + CMSIS（全量 18 个 std_*.c 已在工程里）
├── rtthread-nano/               RT-Thread Nano v4.1.1 内核子集（src/include/libcpu）
├── segger-rtt/                  SEGGER RTT v6.73b
└── eide/                        EIDE(VSCode) 工程：.eide/eide.yml + .cmsis + .pack
```

## 硬件/工具链参数

| 项 | 值 |
|---|---|
| 器件 | CIU32F032x8（CEC Huada，Cortex-M0+，无 FPU） |
| Flash / SRAM | 64 KB / 6 KB |
| 系统时钟 | RCH 48 MHz，AHB/APB 不分频（PCLK = 48 MHz） |
| 中断栈 | startup.s 里的 `Stack_Size` = 512 B（MSP，只给中断/异常用） |
| 堆 | `Heap_Size` = 0；内核无堆模式（`RT_USING_HEAP` 未开） |
| 编译器 | Keil MDK AC5 + MicroLib，C99，`--split_sections` |
| 调试器 | J-Link（`DigitalPressureSwitch.uvoptx` 里已选 `Segger\JL2CM3.dll`） |

镜像基线（`DPS_USING_RTT=0`，实测）：`Code=18828 RO=1456 RW=236 ZI=3524`
⇒ 约 20.0 KB Flash / 3.7 KB SRAM，参数区之外仍有充足空间。

## 构建

**Keil MDK（命令行）**

```bash
cd Template/App/MDK
"D:/keil_stm32/UV4/UV4.exe" -b DigitalPressureSwitch.uvprojx -j0 -o build_log.txt
```

退出码 0 且日志里 `0 Error(s)` 即成功，产物在 `App/MDK/Objects/DigitalPressureSwitch.axf|hex`。

**Keil MDK（GUI）**：直接打开 `App/MDK/DigitalPressureSwitch.uvprojx`。

**EIDE（VSCode）**：用 VSCode 打开 `Template/eide/DigitalPressureSwitch.code-workspace`（已含 `.cmsis` 与
`.pack`，无需联网装包），首次打开让 EIDE 生成/加载项目即可编译。

## 烧录

```bash
cd Template/App/MDK
"D:/keil_stm32/UV4/UV4.exe" -f DigitalPressureSwitch.uvprojx -j0 -o flash_log.txt
```

日志以 `Erase Done. Programming Done. Verify OK` 结束即成功。

注意：

- `DigitalPressureSwitch.uvoptx` 的 J-Link 配置里带探针序列号（`-U<serial>`）。换探针时在
  Keil 的 Options → Debug → Settings 里重新选一次即可。
- J-Link Commander 的 `connect`/`loadfile` 会复位目标且常常留下 halt，RS485/串口无输出时先
  `r` 再 `g`。
- Keil 下载只擦除被编程的扇区，参数页（如有）会保留；要清参数用整片擦除。

## 打开控制台（RTT）

默认 `DPS_USING_RTT = 0`：RTT 代码整体编译剔除、`rt_kprintf` 静默丢弃，镜像最小。
调试期把它改成 1（`App/Include/rtconfig.h`）重新编译，用 J-Link RTT Viewer 或 rtt 工具连上
通道 0，就能看到启动横幅、复位原因、线程心跳和 HardFault 现场。

`dps_rtt.h` 是 RTT 的唯一入口（按文件相对路径 include，不依赖工程 include path）。
应用代码不要直接 `#include "SEGGER_RTT.h"`，统一走这个头文件。

## 日志线程

`app_log.c` 每秒打印一行运行状态到 RTT 通道 0：

```
L 123s P=12.34 W=3.45 r=123456 c=1 s=0 a=0 i=01 R=0
```

`L` 后是运行秒数，`P` 滤波后压力（0.01 MPa）、`W` 按 P10～P13 换算的重量（0.01 t，与 P9 无关）、`r` HX710B 后端滑窗滤波后的完整 24 位原始码、
`r` ADC 原始值、`c` 标定有效、`s` 饱和、`a` 报警码（0=无，1～5=E.1～E.5）、`i` 两路检测输入、
`R` 继电器线圈。
采样无效时 `P=---- W=---- c=0`。报警跳变、菜单操作等事件日志仍由各自模块直接 `rt_kprintf`，
日志线程只负责周期性状态。

**开关**

| 层 | 开关 | 说明 |
|---|---|---|
| 编译期 | `DPS_USING_LOG`（`rtconfig.h`） | 0 = 线程整体剔除、API 退化为空实现；1 = 编译进镜像（默认） |
| 编译期 | `DPS_USING_RTT`（`rtconfig.h`） | 必须为 1 才真正创建线程；RTT 关闭时即使 `DPS_USING_LOG=1` 也不建线程 |
| 运行期 | RTT 下行命令 `log on` / `log off` | 每秒轮询一次；关闭后线程仍存活，可随时再打开 |
| 运行期 | `app_log_set_enabled(bool)` / `app_log_is_enabled()` | 供其它模块调用 |

调试时把 `DPS_USING_LOG` 与 `DPS_USING_RTT` 都设为 1，用 J-Link RTT Viewer（输入框）或
rtt 工具向通道 0 写 `log off` 即可静音。线程优先级 25（低于测量 20）、静态栈 384 B。

## 新增应用代码

1. 源文件放 `App/Source/`，头文件放 `App/Include/`。
2. **两处登记**：`App/MDK/DigitalPressureSwitch.uvprojx`（Keil 分组）和 `eide/.eide/eide.yml`（virtualFolder）。
   只改一处会出现 `L6218E: Undefined symbol` 之类的链接错误。
3. EIDE 的坑：从外部编辑 `eide.yml` 后，必须在 VSCode 里 **Reload Window**（或重新打开项目），
   否则 EIDE 会用内存里的旧工程覆盖 yml，把外部加的条目丢掉。通过 EIDE 界面添加最稳妥。
4. 外设初始化适合放在 `common.c`（声明加到 `common.h`），在 `main()` 里按依赖顺序调用；
   NVIC 优先级与使能放在 `main()` 里、开中断之前。
5. 新外设的 ISR 写进 `interrupts.c`，在 `interrupts.h` 声明。**不要**定义
   `PendSV_Handler` / `SysTick_Handler` / `HardFault_Handler`（它们分别由
   `context_rvds.S` 与 `board.c` 提供，重复定义是链接错误）。

## 新增线程（无堆模式）

`main.c` 文件尾有可直接复制的模板。要点：

- 只用 `rt_thread_init` + 静态栈数组，**不能用** `rt_thread_create` / `rt_malloc`。
- 每个线程栈 256~512 B 起步（`rt_kprintf` 一次约 90~150 B 栈深），TCB 实测 120 B。
- 所有等待用 `rt_thread_mdelay` / `rt_sem_take` 等阻塞接口；裸自旋等标志会饿死 idle →
  IWDG 约 4.1 s 复位。
- 需要 IPC 时：在 `rtconfig.h` 打开对应宏，并把 `rtthread-nano/rt-thread/src/ipc.c`
  加进工程（MDK + eide.yml 两处）。

## 已内置的可靠性机制

- **独立看门狗 IWDG**：`rt_hw_board_init()` 最先启动（约 4.1 s），`main()` 注册空闲线程钩子
  喂狗。启动后不可关闭，只能复位。调试 halt 时由 DBG 寄存器冻结计数，不误复位。
- **HardFault**：`interrupts.c` 强定义 `rt_hw_hard_fault_exception`，用裸 RTT 输出（不依赖
  `rt_kprintf`/内核）打印压栈现场后死循环等 IWDG 复位；`context_rvds.S` 按 EXC_RETURN bit2
  区分线程/中断上下文。
- **复位原因**：`main()` 从 `RCC->CSR2` 快照全部复位标志并打印（bit3=NRST、bit4=POR、
  bit5=SW、bit6=IWDG），随后清除。
- **参数掉电保持**：`param.c` 把 P1～P18（P8 是保存命令，不落盘）、三点标定数据和 P98 零点
  存放在 Flash 最后两页 `0x0800FC00`～`0x0800FFFF`，A/B 双槽轮换 + 序号 + CRC32，擦写中途
  掉电可回退到上一版。应用 IROM 已收缩到 `0xFC00`；普通下载保留参数，整片擦除会清参数。
  上电 `param_init()` 加载合法记录，两槽都无效时写入默认值（P3/P4=2、P18=0，其余说明书
  未给出的项暂为 0）。当前参数布局版本为 3（v2 基础上追加 `zero_offset`）；加载时能识别
  v1（84 B，仅 P1～P18）和 v2（108 B，含标定）记录并按旧长度校验 CRC：v1 的标定字段清零，
  v2 的标定保留、只清零点，随后自动改写为 v3，因此升级不会丢失参数。

## 传感器抽象层与压力换算

`sensor.c` / `sensor.h` 把具体 ADC 挡在业务层之外：

- `sensor_init(&sensor_hx710b_ops)` 绑定后端并初始化芯片（当前后端为 `sensor_hx710b.c`，
  含开机预热、异常码窗口和 10 点滑窗滤波，做法对齐量产参考工程）；
- `sensor_read()` 由测量线程周期调用，返回原始值、压力（0.01 MPa）以及 `calibrated`/`saturated`；
- `sensor_get_last_raw()` 返回测量线程维护的最近原始值（滤波后），供 P99 标定采样，**不访问总线**；
- 三点标定换算为分段线性，范围外按最近一段斜率外推（不再夹紧），`saturated` 仅表示原始值
  超出标定跨度；全程整数运算（`int64_t` 中间量），除法带符号四舍五入；
- 换算结果再减去 P98 零点 `zero_offset` 后输出。

**单读者约定**：只有测量线程访问 HX710B 的 SCK/DOUT。标定菜单只读快照，因此不需要互斥量，
也不要从其它线程直接调用 `hx710b_*`。

正常显示通过 `app_menu_set_normal_value(value, decimals, valid)` 更新；`valid=false`
（未标定或采样超时）显示 `----`。压力固定两位小数，由 `bsp_seg_show_number_fixed()`
负责 `0.24` / `2.40` / `24.00` 这类显示。

## 测量处理与检测/报警

测量线程每 100 ms 的处理链：`sensor_read()` → `app_measure_update()` → `app_alarm_update()`
→ `app_menu_set_normal_value()`。两个模块都不建线程、不访问总线；报警状态机只由测量线程推进。

**`app_measure.c`**：P17 一阶低通（`tau = P17×20 ms`，采样周期 100 ms，Q16 定点）、P9 选择
压力/重量、P1/P2 灵敏度换算。重量换算 `m_kg = P×D²×n/1249`、`W_kg = m_kg×P12/1000 − P13`，
按 0.01 t 显示；P10/P11/P12 任一为 0 视为未配置，重量为 0。

**`app_alarm.c`**：E.1～E.5 判定、锁存/恢复、继电器与指示灯。

| 代码 | 触发条件 |
|---|---|
| E.1 | 检测 1 接通瞬间取基准，工程量相对基准上升 ≥ P1 对应阈值并持续 P3 秒 |
| E.2 | 检测 2 接通瞬间取基准，工程量相对基准下降 ≥ P2 对应阈值并持续 P4 秒 |
| E.3 | 工程量超过 P5（0 = 关闭），持续 300 ms |
| E.4 | 工程量低于 P6（0 = 关闭），且任一检测输入有效，持续 300 ms |
| E.5 | 压力超过 P16（0 = 关闭，恒用 MPa），持续 300 ms |

- 恢复：P7=1 条件消失即自动清除；P7=0 锁存后在正常显示态短按确认键清除。触发后撤防，
  条件先消失才重新武装。
- 输出：任一报警 → 继电器动作。P18=0（常闭）正常吸合/报警释放，P18=1（常开）正常释放/
  报警吸合；复位后线圈默认释放。指示灯 LED2/3/4 = 运行/检测/超载（映射见 `app_alarm.h`）。
- 显示优先级 E.1 > E.2 > E.5 > E.3 > E.4，正常显示态显示 `E.n`。
- 阈值参数为 0 表示该功能关闭（默认值全 0，否则一上电就报警）。P5/P6 的 0.01 单位随 P9
  解释，P16 恒为 0.01 MPa。
- 上述算法/时序是工程约定（说明书 Q-01～Q-14 未定义），改判定只动 `app_alarm.c`，
  改换算只动 `app_measure.c`。

## 参数菜单

`app_menu.c` 用 10 ms 静态线程扫描四个按键并驱动数码管，入口在 `main()` 中、`param_init()`
之后调用 `app_menu_init()`。

| 按键 | 映射 | 菜单作用 |
|---|---|---|
| SW1 / PA3 | `APP_MENU_KEY_SET` | 正常显示时进入密码页；密码页返回正常显示；参数页/P99 标定页作为“移位”键 |
| SW2 / PA4 | `APP_MENU_KEY_UP` | 密码页选参数号 / 参数页按选中位增加（长按连发） |
| SW3 / PA5 | `APP_MENU_KEY_DOWN` | 密码页选参数号 / 参数页按选中位减少（长按连发） |
| SW4 / PA6 | `APP_MENU_KEY_CONFIRM` | 密码页进入参数页或执行动作项；参数页保存并回密码页；P99 确认当前点；长按返回正常显示 |

操作流程：

1. 正常显示短按 SET（菜单键）→ 密码页显示 `P01`；
2. UP/DOWN 选择 `P01…P18/P08/P98/P99`；
3. 短按 CONFIRM（确定键）→ 进入对应参数设置页（P8/P98/P99 为动作项）；
4. 参数页短按 SET → 选位（范围由参数范围决定）；UP/DOWN 按选中位增减；
5. 短按 CONFIRM → 写回参数并立即 `param_save()`；**成功后直接回密码页（不再显示 `1`）**，
   失败显示 `E-1`/`E-2` 约 800 ms 后回密码页；
6. 密码页短按 SET → 返回正常显示；长按 CONFIRM 或静置 30 s 也返回正常显示。

P99 标定页例外：SET 选位、UP/DOWN 调数、CONFIRM 确认当前点并进入下一点；第三点 CONFIRM
保存后回密码页；标定页不参与 30 s 超时（详见下文）。

注意：

- **参数页 CONFIRM 立即写 Flash**；P8 保留为“保存全部”的快捷命令。掉电后按最后一次保存值恢复。
- 参数页选位范围由 `max_value` 的位数决定：
  - P7/P9/P18（0～1）：只有个位；
  - P11（0～99）：个位/十位；
  - P3/P4/P10/P17（0～999）：个位/十位/百位；
  - P1/P2/P13/P14/P15（0～9999）：四位；
  - P12（0～2000）：四位，但千位加到超过 2000 时不动作；
  - P5/P6/P16（0.00～99.99，存储单位 0.01）：0.01/0.10/1.00/10.00 四档。
- 选到当前值为空的高位（例如 P1=0 时选十位）时，该位在开相显示 `0` 并闪烁；按 UP
  加上该位步长后会变成对应数字。选中位有数字时正常闪烁该数字。
- P1～P18 的 min/max/decimals 是待产品确认的工程假设，集中在 `app_menu.c` 的
  `s_menu_items[]` 表；确认后只改该表。
- 正常显示值由测量线程通过 `app_menu_set_normal_value(value, decimals, valid)` 更新；
  未标定或采样超时（`valid=false`）显示 `----`；菜单打开期间不显示该值。
- 正常显示态若有报警锁存，优先显示 `E.1`～`E.5`；此时短按确认键执行手动恢复（P7=0 时有效）。
- 按键业务名称原理图未标注，SW1～SW4 的映射集中在 `app_menu.h` 的四个宏，实物核对后
  只改宏即可。
- 若上板发现数码管四位整体镜像（`P01` 显示成 `10P`），按 `bsp_seg.c` 的注释调整
  `seg_digits[]` 顺序即可，菜单逻辑不用改。

### P98 零点清零

在密码页选到 `P98` 并按 CONFIRM：取当前换算压力（未减旧零点）写入 `zero_offset`，随后
自动 `param_save()`，**成功后直接回密码页（不再显示 `1`）**，失败显示 `E-1`/`E-2`。未标定时
显示 `E-4`，采样超时显示 `E-3`，结果提示后回密码页。零点只做整体平移，不改变三点标定数据；
重新执行 P99 标定时会自动清零。

### P99 三点标定

在密码页选到 `P99` 并按 CONFIRM 进入（操作方式对照量产参考工程）：

1. 每点进入时数码管先显示 `A`/`B`/`C` 约 1 秒，随后显示该点的已知压力（0.01 MPa，两位小数）；
2. SET 短按选位：个分位(0.01) → 十分位(0.10) → 个位(1.00) → 十位(10.00) → 循环；
   选中位每 500 ms 闪烁；
3. UP/DOWN 按选中位增减（1/10/100/1000，即 0.01/0.10/1.00/10.00 MPa），按住 500 ms 后
   每 100 ms 连发；越界不动作（不夹紧，避免跨位跳变）；
4. 给传感器施加该点压力，短按 **CONFIRM**：取测量线程的最近原始值作为该点 ADC（不额外访问
   总线），保存该点并进入下一点；
5. 第 3 点 CONFIRM 后统一校验：压力严格递增、原始值单调（允许随压力上升或下降）、相邻原始
   跨度 ≥ 1000 码。通过则写回参数、清零 P98 零点，并**自动 `param_save()`**，**成功后直接
   回密码页（不再显示 `1`）**；失败显示 `E-1`/`E-2`，密码页再按 SET 回正常显示；
6. 三点不自洽显示 `E-4`，不写 RAM/Flash，原标定不变；采样失败显示 `E-3` 并停留在当前点，
   恢复后可再按 CONFIRM 重试；
7. 标定中长按 CONFIRM 取消并回正常显示，原标定不变；标定页不参与 30 秒超时，只能通过
   第三点 CONFIRM 完成或长按 CONFIRM 取消退出。

标定过程使用局部缓冲，三点全部通过才整体生效。标定完成会调用 `param_save()`，整条参数记录
一起落盘。

## 常见坑

- `RT_USING_LIBC` 必须保留：armcc 下 `rtthread.h` 的 `va_list` 依赖它。
- `rtconfig.h` 里 `RT_USING_IDLE_HOOK` 关掉后，`rt_thread_idle_sethook` 无声明、喂狗失效。
- LPUART1 的内核时钟是 RCH 经预分频（常用 /2 ≈ 24 MHz），UART1/UART2 则直接用 PCLK；
  配波特率时别照抄。
- 用 `std_*` 厂商库时，只把需要的 `Drivers/Lib/Source/*.c` 留在工程里即可（模板已全量放好，
  链接器会丢弃未引用的函数）。
