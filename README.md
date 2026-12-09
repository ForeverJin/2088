# 2088 固件工程（CIU32F032x8 + RT-Thread Nano）

> **2026-12-07 显示板改版**：HT1620 的 SEG 接线改为芯片 SEG0~27 连续对应玻璃 SEG1~28（原 SEG9 断档消除），显示板网络名改为 `TM1620_*`（主控板仍为 `TM1622B_*`，J1 逐脚对应），软件段表已同步。
> **2026-12-04 按新原理图（2088GTTRS485 / 2088GTTRS485-1）更新引脚**：段码屏控制 IC 为 HT1620 四线（CS#=PB3/WR#=PB4/RD#=PB5/DATA=PB6，背光 PB7，主控板网络名沿用 TM1622B_*），
> 温度改为 PA3 上的 GX1832 单总线，按键改为 KEY1~KEY3=PB8/PF1/PF2，RS485 方向脚 PA8（DE 与 /RE 并接）。
> LCM59020 段码屏的通用字段只有 D1~D5，短显示（主值 / P 号 / 7 段前缀 / `E-n`）由段码后端自己从页面模型生成（D6~D8、S22~S24 已接线，供段码自检/后续使用）；操作结果同时保留 RTT 日志（前缀 `menu:`）。
> **压力 ADC 只保留 JHM1400F（硬件 SPI1）**；CS1237 与旧四位数码管驱动已从工程移除（源码保留不编译）。
> **2026-12-08 显示分层**：菜单状态机 → 页面模型（`app_menu_view.c`）→ 显示服务 → 屏幕后端，后端由 `rtconfig.h` 的 `DPS_DISPLAY_PANEL` 条件编译选择（0 = LCM59020 段码屏（当前），1 = ST7567 128×64 点阵屏）；EIDE 里用工具栏的目标按钮选择 `2088` / `2088_ST7567` 两个 Target，Keil 直接改 `rtconfig.h`。点阵屏 Target 可以编译链接，但 `dps_board.h` 里它的引脚是占位值（与现有主控板的 KEY1、背光、HT1620 数据线冲突），上板前必须按点阵屏原理图核对，这组固件不能烧到现有主控板上。
> **报警逻辑（E.1～E.5）、指示灯驱动与 P5～P7/P16 参数已按项目需求删除**。
> 下文涉及数码管、`bsp_seg_*`、`app_menu_set_normal_value()`、HX710B/CS1237 的段落为历史说明，以代码为准。

2088 项目的起始工程：包含 RT-Thread Nano 内核移植层、系统时钟/独立看门狗、
SysTick 节拍、SEGGER RTT 控制台和 HardFault 打印，并带一个静态线程示例。
已包含板级 I/O（按键）、JHM1400F 压力 ADC 采集与传感器抽象层（曲面模型压力换算）、
P9～P17 参数存储与设置菜单，以及测量处理业务层（P17 滤波、P9 压力/重量换算）和日志线程；
**尚未包含** Modbus/RS485 等
产品业务代码，从这里开始增量开发。

硬件接线见 `App/Include/dps_board.h`，原理图说明见 `../原理图/屏幕59020/`；`../DOC/` 提供 `HT1620_HT1620G.md`、`LCM59020_段码排布说明.md`、`JHM1400F_SDK/`、`TM1622B_规格书.md`（上一版显示板，历史）与 `CS1237_ADC_规格书.md`（历史）。

## 目录结构

```
Template/                        工程根（当前目录）
├── App/
│   ├── Include/                 rtconfig.h、dps_board.h（引脚唯一来源）、dps_rtt.h、
│   │                            common.h、main.h、interrupts.h、bsp_*.h、cs1237.h、jhm1400.h、
│   │                            sensor.h（传感器抽象层）、param.h、app_menu.h、
│   │                            app_measure.h（滤波/换算）、app_log.h
│   ├── Source/                  main.c（入口+测量线程）、board.c（RT-Thread 板级移植）、
│   │                            common.c（时钟/看门狗）、interrupts.c（NMI/SVC/HardFault）、
│   │                            bsp_key.c、cs1237.c、jhm1400.c（JHM1400F SPI1）、
│   │                            sensor.c / sensor_cs1237.c / sensor_jhm1400.c、param.c、app_menu.c、
│   │                            app_measure.c、app_log.c
│   └── MDK/                     2088.uvprojx / .uvoptx / startup.s / JLinkSettings.ini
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
| 调试器 | J-Link（`2088.uvoptx` 里已选 `Segger\JL2CM3.dll`） |

镜像基线（`DPS_USING_RTT=0`，实测）：`Code=18828 RO=1456 RW=236 ZI=3524`
⇒ 约 20.0 KB Flash / 3.7 KB SRAM，参数区之外仍有充足空间。

## 构建

**Keil MDK（命令行）**

```bash
cd Template/App/MDK
"D:/keil_stm32/UV4/UV4.exe" -b 2088.uvprojx -j0 -o build_log.txt
```

退出码 0 且日志里 `0 Error(s)` 即成功，产物在 `App/MDK/Objects/2088.axf|hex`。

**Keil MDK（GUI）**：直接打开 `App/MDK/2088.uvprojx`。

**EIDE（VSCode）**：用 VSCode 打开 `Template/eide/2088.code-workspace`（已含 `.cmsis` 与
`.pack`，无需联网装包），首次打开让 EIDE 生成/加载项目即可编译。

## 烧录

```bash
cd Template/App/MDK
"D:/keil_stm32/UV4/UV4.exe" -f 2088.uvprojx -j0 -o flash_log.txt
```

日志以 `Erase Done. Programming Done. Verify OK` 结束即成功。

注意：

- `2088.uvoptx` 的 J-Link 配置里带探针序列号（`-U<serial>`）。换探针时在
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
L 123s P=12.34 W=3.45 r=123456 c=1 s=0 T=25.3
```

`L` 后是运行秒数，`P` 滤波后压力（0.01 MPa）、`W` 按 P10～P13 换算的重量（0.01 t，与 P9 无关）、`r` JHM1400F 的原始码（原始模式为 24 位补码、校准模式为 20 位 %FS 左移 4 位）、
`c` 标定有效、`s` 饱和、`T` GX1832 温度（0.1 °C）。
采样无效时 `P=---- W=---- c=0`。菜单操作等事件日志仍由各自模块直接 `rt_kprintf`，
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
2. **两处登记**：`App/MDK/2088.uvprojx`（Keil 分组）和 `eide/.eide/eide.yml`（virtualFolder）。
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
- **参数掉电保持**：`param.c` 把 P1～P3、P9～P15、P17（P8 是保存命令，不落盘）、标定模型和
  P98 零点存放在 Flash 最后两页 `0x0800FC00`～`0x0800FFFF`，A/B 双槽轮换 + 序号 + CRC32，
  擦写中途掉电可回退到上一版。应用 IROM 已收缩到 `0xFC00`；普通下载保留参数，整片擦除会清参数。
  上电 `param_init()` 加载合法记录，两槽都无效时写入默认值（说明书未给出的项暂为 0）。
  当前参数布局版本为 10（数据 104 B、记录 120 B）；只支持当前布局，旧版本记录直接回落默认值
  （开发阶段不保留迁移路径）。

## 传感器抽象层与压力换算

`sensor.c` / `sensor.h` 把具体 ADC 挡在业务层之外：

- `sensor_init(SENSOR_DEFAULT_OPS)` 绑定后端并初始化芯片（固定 JHM1400F，硬件 SPI1）；
- `sensor_read()` 由测量线程周期调用，返回原始值、压力（0.01 MPa）以及 `calibrated`/`saturated`；
- `sensor_get_last_raw()` 返回测量线程维护的最近原始值（滤波后），供 P97/P96 标定采样，**不访问总线**；
- 压力换算只走 `sensor_cal.c` 的曲面模型（多点/温度补偿），模型无效或反解失败时读数无效；
  `saturated` 表示超出标定范围或温度降级，供日志观察；
- 换算结果再减去 P98 零点 `zero_offset` 后输出。

**单读者约定**：只有测量线程访问压力 ADC 总线（JHM1400F 的 SPI1）。
标定菜单只读快照，因此不需要互斥量，也不要从其它线程直接调用 `jhm1400_*`。

正常显示通过页面模型 `app_menu_view.c` → `display_screen_show()` 提交，具体排版在屏幕后端里；`valid=false`（未标定或采样超时）
显示 `----`。压力固定两位小数，段码屏显示 D1~D5 五位。

## 测量处理

测量线程每 100 ms 的处理链：`sensor_read()` → `app_measure_update()`，模块不建线程、不访问总线。

**`app_measure.c`**：P17 一阶低通（`tau = P17×20 ms`，采样周期 100 ms，Q16 定点）、P9 选择
压力/重量。重量换算 `m_kg = P×D²×n/1249`、`W_kg = m_kg×P12/1000 − P13`，
按 0.01 t 显示；P10/P11/P12 任一为 0 视为未配置，重量为 0。

**报警层已整体删除**：`app_alarm.c/h`（E.1～E.5 判定、锁存/恢复、指示灯）、`bsp_gpio.c/h`
（指示灯驱动）以及 P5～P7/P16 参数都不再存在。测量线程只刷新测量快照供日志线程读取。

## 参数菜单

`app_menu.c` 用 10 ms 静态线程扫描三个按键（SET/UP/DOWN）并推进菜单状态机，入口在 `main()`
中、`param_init()` 之后调用 `app_menu_init()`。菜单经页面模型 `app_menu_view.c` → `display_screen_show()` 显示（屏幕 A 的 LCM59020 段码后端取 5 位短显示），
同时保留 RTT 日志（前缀 `menu:`）。

| 按键 | 映射 | 菜单作用 |
|---|---|---|
| SW1 / KEY1 / PB8 | `APP_MENU_KEY_DOWN` | 密码页选参数号 / 参数页与标定页减少数值（按住加速） |
| SW2 / KEY2 / PF1 | `APP_MENU_KEY_UP` | 密码页选参数号 / 参数页与标定页增加数值（按住加速） |
| SW3 / KEY3 / PF2 | `APP_MENU_KEY_SET` | 短按：正常态进密码页 / 密码页进入参数页或执行动作项 / 参数页保存 / 标定页确认当前点；长按：返回正常态或取消编辑、标定 |

操作流程：

1. 正常态短按 SET → 密码页显示 `P01`；
2. UP/DOWN 选择 `P01…P99`（有定义的是 P1～P3、P9～P15、P17、P08、P96、P97、P98）；
3. 短按 SET → 进入对应参数页（P8/P96/P97/P98 为动作项）；
4. 参数页 UP/DOWN 直接调整整个值：短按 ±1，按住 500 ms 后每 100 ms 连发，
   2 s/4 s/6 s 后步进升为 10/100/1000；到 min/max 夹紧；
5. 短按 SET → 写回参数并立即 `param_save()`；成功后显示 `SAVED` 约 800 ms 再回密码页，
   失败记录 `E-n` 约 800 ms 后回密码页；
6. 密码页长按 SET 或静置 30 s → 返回正常态；参数页长按 SET 取消编辑并返回正常态。

注意：

- **参数页短按 SET 立即写 Flash**；P8 保留为“保存全部”的快捷命令。掉电后按最后一次保存值恢复。
- P9～P15、P17 的 min/max/decimals 是待产品确认的工程假设，集中在 `app_menu.c` 的
  `s_menu_items[]` 表；确认后只改该表。
- 按键业务名称原理图未标注，当前按“KEY1=DOWN、KEY2=UP、KEY3=SET”假定；映射集中在
  `app_menu.h` 的三个宏，实物核对后只改宏即可。

### P98 零点清零

在密码页选到 `P98` 并短按 SET：取当前换算压力（未减旧零点）写入 `zero_offset`，随后
自动 `param_save()`，**成功后显示 `SAVED` 约 800 ms 再回密码页**，失败记录 `E-1`/`E-2`。未标定返回 `E-4`，
采样超时返回 `E-3`，结果提示后回密码页。零点只做整体平移，不改变标定模型；
重新执行 P97/P96 标定时会自动清零。

### P97 / P96 标定

- **P97 多点拟合（单温度 N=1）**：选压力点数 M（3~8），逐点施加压力并短按 SET，设备等待
  5 个新样本稳定（极差 ≤ 5000 计数，约 0.5 s，超时 3 s）后录入；最后一点拟合，通过才写模型、
  清零 P98 零点并落盘。
- **P96 温度补偿（M 个压力点 × N 个温度点，N=2~7）**：按键前端只负责交互，网格、校验、
  稳定判定、拟合与落盘都在 `app_cal` 接口层；拟合结束后逐点打印 `cal: p,t,u`，可直接存成
  CSV 用 `tools/cal_surface_ref.py --csv` 复核。

两者共用同一组曲面模型字段，后做的覆盖先做的；标定页不参与 30 秒超时，长按 SET 取消。

## 常见坑

- `RT_USING_LIBC` 必须保留：armcc 下 `rtthread.h` 的 `va_list` 依赖它。
- `rtconfig.h` 里 `RT_USING_IDLE_HOOK` 关掉后，`rt_thread_idle_sethook` 无声明、喂狗失效。
- LPUART1 的内核时钟是 RCH 经预分频（常用 /2 ≈ 24 MHz），UART1/UART2 则直接用 PCLK；
  配波特率时别照抄。
- 用 `std_*` 厂商库时，只把需要的 `Drivers/Lib/Source/*.c` 留在工程里即可（模板已全量放好，
  链接器会丢弃未引用的函数）。
