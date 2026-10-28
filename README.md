# Digital Pressure Switch 固件工程（CIU32F032x8 + RT-Thread Nano）

Digital Pressure Switch 项目的起始工程：包含 RT-Thread Nano 内核移植层、系统时钟/独立看门狗、
SysTick 节拍、SEGGER RTT 控制台和 HardFault 打印，并带一个静态线程示例。
**尚未包含**产品业务代码（雷达、滤波、Modbus、参数存储、RS485、日志线程等），从这里开始增量开发。

硬件接线、MCU 全引脚分配、外部接口和图纸核查项见 [硬件连接说明](../DOC/硬件连接说明.md)。

## 目录结构

```
Template/                        工程根（当前目录）
├── App/
│   ├── Include/                 rtconfig.h（内核配置）、dps_rtt.h（RTT统一入口）、
│   │                            common.h、main.h、interrupts.h
│   ├── Source/                  main.c（入口+示例线程）、board.c（RT-Thread 板级移植）、
│   │                            common.c（时钟/看门狗）、interrupts.c（NMI/SVC/HardFault）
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

镜像基线（`DPS_USING_RTT=0`，实测）：`Code=6968 RO=624 RW=92 ZI=2044`
⇒ 约 7.5 KB Flash / 2.1 KB SRAM，剩余空间充裕。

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

## 常见坑

- `RT_USING_LIBC` 必须保留：armcc 下 `rtthread.h` 的 `va_list` 依赖它。
- `rtconfig.h` 里 `RT_USING_IDLE_HOOK` 关掉后，`rt_thread_idle_sethook` 无声明、喂狗失效。
- LPUART1 的内核时钟是 RCH 经预分频（常用 /2 ≈ 24 MHz），UART1/UART2 则直接用 PCLK；
  配波特率时别照抄。
- 用 `std_*` 厂商库时，只把需要的 `Drivers/Lib/Source/*.c` 留在工程里即可（模板已全量放好，
  链接器会丢弃未引用的函数）。
