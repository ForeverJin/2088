# 2088 Bootloader（RS485 有线升级）

单槽方案：Flash 里只存一套应用镜像，Bootloader 只负责“有线刷固件”。
分区表以 `Bootloader/Include/bl_layout.h` 为唯一来源（带编译期自检）。

| 项目 | 值 |
|---|---|
| 芯片 / Flash / RAM | CIU32F032x8，64 KB Flash（页 512 B），6 KB SRAM |
| Bootloader 入口 | `0x08000000`，IROM 大小 `0x1E00`（7.5 KB） |
| 通信接口 | RS485：UART2（PA9 TX / PA10 RX，AF2）+ 方向脚 PA8（高=发送，低=接收） |
| 物理参数 | 8N1，固定 115200（`Bootloader/Include/bl_uart.h` 的 `BL_UART_BAUD`） |
| 协议 | 自定义帧（见下文），协议版本 `BL_PROTO_VERSION = 3`（DATA 128 B 密文/块，顺序发送） |
| 上位机 | `tools/bl_flash.py`（Python 3 + pyserial） |
| Bootloader 占用 | 约 5.1 KB（`Code=4928 RO=300 RW=24 ZI=1176`，`-O3`） |
| 依赖 | 无 RT-Thread / 无 RTT / 无显示输出；复用 `App/BSP/common.c`（时钟）与 `App/Include/dps_board.h`（引脚） |

---

## 1. Flash 分区

| 区域 | 地址范围 | 大小 | 说明 |
|---|---|---|---|
| Bootloader 代码 | `0x08000000`–`0x08001DFF` | 7.5 KB | 本目录源码，Keil 工程 `MDK/2088BL.uvprojx` |
| 启动记录 | `0x08001E00`–`0x08001FFF` | 512 B（1 页） | 记录有效镜像的长度与 CRC32；写它就是升级提交点 |
| 应用 | `0x08002000`–`0x0800FBFF` | 55 KB（`0xDC00`） | 向量表必须在 `0x08002000` |
| 参数 A / B | `0x0800FC00`–`0x0800FFFF` | 1 KB（2 页） | `param.c` 的参数双槽，地址与改动前一致 |

- 写保护（WRP）一位管 8 KB：Bootloader 跳转应用前把 WRP bit0 清 0，保护 `0x08000000` 起 8 KB（代码 + 启动记录）。应用运行期间这两块不可擦写；应用写参数时 `param.c` 只临时放开第 7 区并恢复原值，bit0 保持保护。
- Bootloader 从不用整片擦除，也拒绝长度超过 `0xDC00` 的镜像（最后两页是参数）。
- 应用工程链接地址已同步：`App/MDK/2088.uvprojx`、`App/MDK/2088_ST7567.uvprojx`（`<Cpu>`、`IROM`、`OCR_RVCT4`）与两份 `eide.yml` 的 IROM 均为起始 `0x08002000`、大小 `0xDC00`，IRAM 缩到 `0x17F8` 留出握手区。

### 1.1 启动记录（16 字节，小端）

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 4 | `magic` | `0x314C4231`（小端字节 `31 42 4C 31`，读作 `"1BL1"`） |
| 4 | 4 | `length` | 镜像字节数，1 ~ `0xDC00` |
| 8 | 4 | `crc32` | `[0x08002000, 0x08002000 + length)` 的 CRC32 |
| 12 | 4 | `check` | 前 12 字节（`magic..crc32`）的 CRC32，用于检测记录半写/损坏 |

CRC32 口径：反射多项式 `0xEDB88320`，初值 `0xFFFFFFFF`，结果异或 `0xFFFFFFFF`（与 `zlib.crc32()`、`param.c` 一致）。

---

## 2. 启动流程与入口

```
上电
 │
 ├─ system_clock_config()（RCH 48 MHz）
 ├─ SysTick 1 ms 节拍
 │
 ├─ KEY2(PF1) 与 KEY3(PF2) 同时按住（按下=低；20 ms + 10 ms 两次确认）
 │      └─ 是 ──→ 升级模式（手动强制）
 │
 ├─ RAM 握手字 0x200017F8 = {MAGIC, ~MAGIC} 且 复位原因为软件复位（应用经 485 指令请求）
 │      └─ 是 ──→ 升级模式（这两个字读完总是清零）
 │
 ├─ 否则读启动记录
 │      ├─ 记录有效（magic/length/check）：
 │      │      ├─ 向量表合理 且 整片 CRC32 相符 → 跳转应用
 │      │      └─ 否则 ──→ 升级模式
 │      │
 │      └─ 记录无效：
 │             ├─ 记录页前 16 字节全 0xFF（空白） 且 向量表合理
 │             │      └─ “首次烧录采纳”：按应用区最后一个非空页算 length/CRC32，
 │             │         写入启动记录 → 跳转应用
 │             └─ 否则 ──→ 升级模式
 │
 └─ 升级模式：RS485 收命令，直到 END 提交成功或 REBOOT → 复位
```

进入升级模式有三种方式：

- **KEY2 + KEY3**：`dps_board.h` 的 `DPS_KEY2_*`（PF1）/`DPS_KEY3_*`（PF2）。配置为输入、不开内部上下拉（板上已有 10 k 上拉 + 100 nF，按下为低）。应用没跑、应用已损坏时也能用。
- **应用经 485 指令请求**（应用正常运行、485 通着时）：主站写应用的 Modbus 动作寄存器 **`0x0022` = `0x5AA5`**（`app_modbus.c` 的 `MB_SRC_ACT_BOOTLOADER`）→ 应用先应答，再往 `BL_HANDSHAKE_ADDR`（`0x200017F8`）写 `{0x5AA5C0DE, ~0x5AA5C0DE}` → 约 20 ms 后 `NVIC_SystemReset()`。Bootloader 上电时见“复位原因为软件复位 + 两个握手字匹配”就直接进升级模式。上位机：`python tools/modbus_test.py --port COM5 --bootloader`（按应用当前的波特率/从站地址，默认 9600 / 1）。这种入口有“后悔药”：若 60 s（`BL_IDLE_RETURN_MS`）内没有收到非 PING 的 CRC 正确帧（上位机在线保活 PING 不刷新该计时，避免误触后被软件保活永久挂在升级模式），且应用镜像仍然有效（还没写过应用页），Bootloader 自动软复位回应用；按键入口和镜像已失效时不做这个回退。
- **镜像无效**：记录缺失 / CRC 不符 / 向量表不合理，自动留在升级模式。

握手字说明：

- 占 6 KB RAM 的最后 8 字节（`0x200017F8`~`0x200017FF`）。应用工程 IRAM 已缩到 `0x17F8` 把这段留空（`bl_layout.h` 有 `bl_layout_check_handshake_ram_end` 自检；`app_modbus.c` 直接 `#include "../../Bootloader/Include/bl_layout.h"` 取宏）。
- 只认“软件复位标志（`RCC->CSR2` bit5）+ 魔数”，冷上电 SRAM 内容随机，不会误触发。
- Bootloader 读取后**总是清零**这两个字，避免残留魔数让之后的无关软件复位再进升级模式；升级结束时 Bootloader 自己的软复位因此不会再进升级模式。
- 软复位不影响 Flash 参数；Bootloader 不清复位标志，应用的启动打印仍会显示 SW 复位。

其他：

- **向量表合理**：初始 SP 在 `0x20000000`~`0x20001800` 内且 4 字节对齐；复位向量在 `[APP_BASE + 8, APP_END)` 内且 bit0 = 1（Thumb）。
- **首次烧录采纳**：面向“J-Link 直接烧 Bootloader + 应用两个 hex，记录页没写过”的场景；只认整页空白，记录页非空且无效时不会采纳（留在升级模式等重传）。
- **跳转**：先清 WRP bit0（保护 8 KB），停 SysTick、清 NVIC 使能与挂起位，然后用嵌入式汇编完成：换 MSP → 写 `SCB->VTOR = 0x08002000` → `DSB/ISB` → 开中断 → `BX` 复位向量。应用的 `SystemInit()` 会再次设置 VTOR 并配置时钟。
- **看门狗**：`main()` 最先调用 `iwdg_init()`（溢出约 4.1 s，与应用同周期），升级模式主循环每轮 `std_iwdg_refresh()`；初始化或协议处理卡死会复位回 Bootloader。跳转后应用会再调一次 `iwdg_init()`（写相同周期）并由空闲线程喂狗。485 指令入口的 60 s 空闲回退也在这个主循环里轮询。
- 升级时段码屏不驱动、无日志输出，只有 RS485 应答。

---

## 3. 物理层与收发约定

| 项 | 约定 |
|---|---|
| 串口 | UART2，PA9=TX、PA10=RX（AF2），8N1 |
| 波特率 | 固定 `BL_UART_BAUD`（默认 115200），上位机 `--baud` 必须一致 |
| 方向控制 | PA8：高=发送，低=接收；发送等 TC 后才拉低（防止末字节被截断） |
| 收发模型 | Bootloader 侧轮询，无中断；一问一答，同一时刻只有一帧在途 |
| 接收同步 | 逐字节找 `AA 55`；帧内每字节等待上限 100 ms，超时丢弃后重新同步 |
| 重发 | 协议层不重发；由上位机在超时或收到 `ERR_FLASH`/`ERR_VERIFY` 时重发同一帧 |
| 半双工 | 上位机发送完成后自行切回接收再等应答；多字节字段均为小端 |

---

## 4. 帧格式

```
偏移  字段     长度   说明
 0    SOF0      1     0xAA
 1    SOF1      1     0x55
 2    CMD       1     请求：命令码；应答：请求 CMD | 0x80
 3    SEQ       1     请求：DATA 为块数低 8 位（mod 256 滚动），其余 0；应答：原样回显
 4    LEN_L     1     负载字节数，低 8 位
 5    LEN_H     1     负载字节数，高 8 位
 6    PAYLOAD   LEN   负载（0 ~ 128 字节，协议 v3：密文）
 6+LEN CRC_L    1     CRC16 低字节
 7+LEN CRC_H    1     CRC16 高字节
```

- **CRC16**：Modbus CRC16（反射多项式 `0xA001`，初值 `0xFFFF`，无结果异或），覆盖 `CMD` 到 `PAYLOAD` 末尾（即偏移 2 起、长度 `4 + LEN`），**不含 `AA 55`**。
- 应答负载固定以 `STATUS`（1 字节）开头，后接该命令规定的附加数据。
- `LEN > 128` 的帧直接丢弃（不应答）。

---

## 5. 命令

| CMD | 名称 | 请求负载 | 应答附加数据（STATUS 之后） | 说明 |
|---|---|---|---|---|
| `0x01` | PING | 无（LEN=0） | `PROTO_VER`(1) + `SLOT_PAGES`(u16 LE) | 确认设备在升级模式并取协议版本、应用区页数（本工程 110 页） |
| `0x02` | BEGIN | `TOTAL_LEN`(u32 LE)，1 ~ APP_SIZE | 无 | 开始一次升级会话；不改 Flash |
| `0x03` | DATA | 块数据密文（1 ~ 128 B）；`SEQ` = 块数低 8 位（mod 256 滚动） | 无 | 设备按块偏移 ChaCha20 解密后写入 `APP_BASE + 块号*128`；块号 %4==0 先擦所在 Flash 页。必须按块号顺序发送；重发刚成功的块幂等；跳块/倒回 `ERR_RANGE` |
| `0x04` | END | `TOTAL_LEN`(u32 LE) + `IMAGE_CRC32`(u32 LE) | 无 | 重算整片 CRC32、检查向量表，全部通过才写启动记录；应答后复位 |
| `0x05` | REBOOT | 无（LEN=0） | 无 | 应答后复位（放弃升级；旧应用若仍完整则正常启动） |

### 5.1 各命令校验与语义

**PING**
- 应答附加数据：`PROTO_VER = 3`；`SLOT_PAGES = APP_SIZE / 512 = 110 (0x006E)`。

**BEGIN**
- `TOTAL_LEN` 必须满足 `1 <= TOTAL_LEN <= 0xDC00`，否则 `ERR_RANGE`。
- 成功会重置会话：记下 `TOTAL_LEN`，块偏移与块数清零，进入“已开始”状态（块数据必须按块号顺序发送）。
- 不改 Flash：旧启动记录与旧镜像在写好新页之前仍保持一致，升级中止可继续启动旧应用。

**DATA（协议 v3：128 B 密文/块）**
- 未 BEGIN 时返回 `ERR_STATE`；`LEN` 为 0 或 >128 返回 `ERR_LEN`。
- 块偏移 `块号*128`（`SEQ` 取块数低 8 位，mod 256 滚动，块数可超过 255）必须小于 `TOTAL_LEN`，否则 `ERR_RANGE`。
- 本块期望长度 = `min(128, TOTAL_LEN - 块偏移)`，`LEN` 必须与之相等，否则 `ERR_LEN`（中间块必须 128，末块可短）。
- `SEQ` 必须等于“下一块”（顺序发送）；重发“刚成功的那一块”幂等（解密后同数据重编程）；跳块/倒回返回 `ERR_RANGE`。
- 动作：负载是 **ChaCha20 密文**（密钥/nonce 见 `chacha20.c`，与上位机 `DEFAULT_UPDATE_KEY/NONCE` 一致），设备按块偏移解密 → 块号 %4==0 的块先擦所在 512 B Flash 页 → 按字（4 字节）写入，末尾不足 4 字节用 `0xFF` 补齐 → 回读比对已写字节。
- 错误：擦除/编程失败 `ERR_FLASH`（`0x04`），回读不一致 `ERR_VERIFY`（`0x05`）；此时重发同一块即可。
- **为什么一块只有 128 B**：实测 CH340 USB-RS485 适配器对 264/520 B 的长帧会在中部确定性插入 2 个杂散字节（CRC 失败被静默丢弃，重发同样失败）；136 B 帧连续发送无损坏。协议 v2 因此把 DATA 负载从 512 降到 128，并把 `SEQ` 改为滚动序号（v1 的页号语义在 256 块处会回绕，281 块的镜像刷不过去）。
- **加密边界（诚实声明）**：加密只保护“升级文件”和“传输线”两段；已售设备的 Flash 保护要靠产线开 RDP 1 级（当前未开，SWD 可整片读出，密钥也读得出）；防伪造固件要 HMAC/签名，均未实现。固定密钥+nonce = 固定密钥流，强度定位是“防拿文件直接反编译”，不是密码学级机密性。

**END**
- 未 BEGIN 时 `ERR_STATE`；`LEN != 8` 为 `ERR_LEN`。
- `TOTAL_LEN` 必须与 BEGIN 相同，否则 `ERR_RANGE`。
- 重算 `[APP_BASE, APP_BASE + TOTAL_LEN)` 的 CRC32，与 `IMAGE_CRC32` 不符返回 `ERR_CRC`（`0x06`）。
- 检查应用区向量表，不合理返回 `ERR_IMAGE`（`0x08`）。
- 通过后擦写启动记录页并回读校验（失败 `ERR_FLASH`），成功应答 `OK`，约 20 ms 后 `NVIC_SystemReset()`；复位后上电校验通过即启动新应用。
- 记录写成功是**提交点**：此前任何掉电/复位都会让上电校验失败并留在升级模式（见第 7 节）。

**REBOOT**
- `LEN != 0` 返回 `ERR_LEN`；应答 `OK` 后约 20 ms 复位。

### 5.2 状态码（应答负载首字节）

| 值 | 名称 | 含义 |
|---|---|---|
| `0x00` | OK | 成功 |
| `0x01` | ERR_CMD | 未知命令 |
| `0x02` | ERR_LEN | 负载长度与命令不符（或 DATA 块长度不对） |
| `0x03` | ERR_RANGE | 长度/块号/地址越界 |
| `0x04` | ERR_FLASH | Flash 解锁、擦除或编程失败 |
| `0x05` | ERR_VERIFY | 写入后回读不一致 |
| `0x06` | ERR_CRC | END 的整片 CRC32 不符 |
| `0x07` | ERR_STATE | 状态错误（未 BEGIN 就发 DATA/END） |
| `0x08` | ERR_IMAGE | 镜像向量表不合理（SP/复位向量不在合法范围） |

### 5.3 示例帧（实际字节，小端）

```text
PING 请求:
  AA 55 01 00 00 00 01 D8
PING 应答（STATUS=00, 版本=03, 页数=006E）:
  AA 55 81 00 04 00 00 03 6E 00 54 43

BEGIN，镜像 0x1234 (4660) 字节:
  请求  AA 55 02 00 04 00 34 12 00 00 6E 63
  应答  AA 55 82 00 01 00 00 0D DE

完整小示例（仅演示字节序与 CRC，不是有效固件；4 字节镜像 DE AD BE EF，明文 CRC32=0x7C9CA35A。
协议 v3 中 DATA 负载是 ChaCha20 密文，DE AD BE EF 在偏移 0 处加密后为 A4 81 27 BB）:
  BEGIN 请求  AA 55 02 00 04 00 04 00 00 00 C1 66
  DATA  请求  AA 55 03 00 04 00 A4 81 27 BB 29 01      (SEQ=0, LEN=4, 负载=密文)
  DATA  应答  AA 55 83 00 01 00 00 30 1E
  END   请求  AA 55 04 00 08 00 04 00 00 00 5A A3 9C 7C 9F CF   (CRC32 按明文算)
  END   应答  AA 55 84 00 01 00 00 85 DE

END 校验失败（ERR_CRC = 06）:
  AA 55 84 00 01 00 06 05 DC

未知命令 0x7F，SEQ=5（ERR_CMD = 01）:
  AA 55 FF 05 01 00 01 A0 D8
```

---

## 6. 上位机：`tools/bl_flash.py`

```bash
python tools/bl_flash.py --port COM5 --ping        # 只确认在升级模式
python tools/bl_flash.py --port COM5 flash App/MDK/Objects/2088.hex
python tools/bl_flash.py --port COM5 --reboot      # 放弃升级并复位
```

参数：`--port`（必填）、`--baud`（默认 115200，与 `BL_UART_BAUD` 一致）、`--key`（64 个十六进制字符的镜像密钥，仅明文 .hex/.bin 需要；缺省用内置密钥，须与 `chacha20.c` 的 `s_key` 一致）。

- `flash` 流程：解析文件 → PING → BEGIN(len) → 逐块 DATA（128 B 密文，块号 0 起，`SEQ` 取低 8 位滚动）→ END(len, 明文 zlib.crc32)。
- 固件文件三种形态：
  - **`.enc`（推荐，可外发）**：`build_release.py` 产出的预加密文件——16 B 头（`ENC1` | 格式 1 | 头长 16 | 总长 u32 | 明文 CRC32 u32，均小端）+ ChaCha20 密文流。工具**直传密文、不需要密钥**，END CRC32 用头里的明文 CRC32。
  - `.hex`：Intel HEX，数据基址必须等于 `0x08002000`（否则报“应用工程 IROM 必须重定位到 0x08002000”）；记录间空隙按 0xFF 填充；长度 1 ~ `0xDC00`。**明文，发送时加密**（内部调试用）。
  - `.bin`：从应用区起始算，长度 1 ~ `0xDC00`。明文，同上。
- 超时与重发：PING 1 s × 3；BEGIN 1.5 s × 5；DATA 2 s × 5；END 5 s × 5。超时、`ERR_FLASH`、`ERR_VERIFY` 重发同一帧；其它非 OK 立即报错退出。
- 会话恢复：DATA 收到 `ERR_STATE`/`ERR_RANGE`（设备中途复位导致会话或块序号丢失）时，自动重新 BEGIN 并从块 0 继续；已写块会被重写一遍相同内容（幂等），只是多花几秒。若设备在写第一块之前就复位回了应用，工具会报无应答，重新执行即可。
- 输出示例：`镜像 2088.hex：35932 字节，CRC32=0x08204582` → 每 64 块报进度 → `升级完成，设备复位后启动新固件。`（实测 13.3 s）
- 耗时（36 KB 估算）：115200 约 5 s（实测 13.3 s，含每块应答往返与 Flash 擦写）；把 `BL_UART_BAUD` 改成 9600（重新编译 Bootloader）后约 40 s ~ 1 分钟。

---

## 7. 升级流程与掉电语义

```
主机                                     设备（升级模式）
 │ 上电按住 KEY2+KEY3  ─────────────────→ 停在升级模式
 │ PING ───────────────────────────────→ 应答 版本/页数
 │ BEGIN(TOTAL_LEN) ───────────────────→ 应答 OK（不改 Flash）
 │ DATA(SEQ=0, 128 B) ─────────────────→ 擦/写/验第 0 页 → 应答
 │ DATA(SEQ=1, 128 B) ─────────────────→ ...
 │ ... (SEQ = 0 .. 块数-1，低 8 位滚动)
 │ END(TOTAL_LEN, CRC32) ──────────────→ 重算 CRC + 查向量表 + 写记录
 │  ←────────────────────────────────── 应答 OK，约 20 ms 后复位
 │                                      上电：记录有效 → 启动新应用
```

| 掉电/复位时刻 | 下次上电结果 |
|---|---|
| 未开始或 BEGIN 后还没写任何页 | 旧记录与旧镜像仍然一致 → 启动旧应用 |
| 已写入部分页（记录未变） | 旧记录 CRC 对不上被改写的区域 → 停在升级模式，等重传 |
| END 校验通过后、写记录过程中或写完前 | 记录页损坏/非空白 → 不采纳 → 停在升级模式，等重传；若恰好在擦除后、编程前掉电（记录页整页空白）→ 走“首次烧录采纳”，此时应用区已是校验通过的新镜像 → 采纳并启动新应用。两种情况都可恢复 |
| 记录写完 | 启动新应用 |

升级失败不会变砖：Bootloader 始终在 `0x08000000`，失效的镜像无法通过校验，上电自然停在升级模式，重新刷写即可。
代价是**单槽**：升级中途掉电后设备停在升级模式等待重传，不能自动回退到旧版本。

---

## 8. 上板操作

1. 编译（本机 Keil 路径为 `D:/Keil_v5`；CLAUDE.md 里沿用的是仓库文档旧路径 `D:/keil_stm32`）：

   ```bash
   cd Bootloader/MDK && "D:/Keil_v5/UV4/UV4.exe" -b 2088BL.uvprojx -j0 -o build_log.txt
   cd App/MDK && "D:/Keil_v5/UV4/UV4.exe" -b 2088.uvprojx -j0 -o build_log.txt
   ```

   产物：`Bootloader/MDK/Objects/2088BL.hex`（含 `0x08000000` 起 5.1 KB）与 `App/MDK/Objects/2088.hex`（含 `0x08002000` 起 35932 B）。

2. **首次烧录（或整片擦除后）**：J-Link/Keil 先下载 `2088BL.hex`，再下载 `2088.hex`（保持 “Erase Sectors”，不要整片擦除）。
   第一次上电记录页为空白，Bootloader 采纳应用区内容并写记录 → 启动应用。
   旧布局（应用原在 `0x08000000`）的板子若记录页残留旧应用字节，不会被采纳，上电会停在升级模式：用 `bl_flash.py` 刷一次应用即可。

3. **现场升级**：进入升级模式有两种方式 ——
   - 断电 → 同时按住 **KEY2 + KEY3** 上电（应用不在跑或已损坏时也能用）；
   - 应用正常运行时直接发指令：`python tools/modbus_test.py --port COMx --baud <应用波特率> --addr <从站地址> --bootloader`（写 0x0022=0x5AA5，应用应答后自动软复位进升级模式；应用默认 9600 / 从站 1，Bootloader 的 115200 是进入之后才用）。

   然后 `python tools/bl_flash.py --port COMx flash 2088_app.enc`（推荐：发布脚本产出的预加密文件，直传密文；也可用明文 .hex/.bin，仅限内部）→ 设备复位进入新固件。

4. **改了应用后用 J-Link 直接下载**：旧启动记录还在，CRC 对不上 → 上电停在升级模式；用 `bl_flash.py` 刷一次应用即可（END 会重写记录），或整片擦除后按第 2 步重烧。

---

## 9. 目录与文件

```
Bootloader/
├── README.md              本文件（协议/分区/流程）
├── Include/
│   ├── bl_layout.h        分区表 + 编译期自检（Flash 地址/对齐/合计 64 KB）
│   ├── bl_sys.h           毫秒时基
│   ├── bl_uart.h          RS485 轮询收发（BL_UART_BAUD）
│   ├── bl_flash.h         Flash 擦写、CRC32、启动记录、启动判定
│   └── bl_proto.h         帧格式与命令（文件头有简版说明）
├── Source/
│   ├── main.c             入口、按键/握手检测、跳转
│   ├── bl_sys.c           SysTick 1 ms
│   ├── bl_uart.c          UART2 + PA8 方向脚
│   ├── bl_flash.c         页擦写/校验、CRC32、记录读写、首次烧录采纳、WRP
│   └── bl_proto.c         收帧/应答/命令处理
└── MDK/
    ├── 2088BL.uvprojx     Keil 工程（IROM 0x08000000 / 0x1E00，IRAM 0x1800）
    └── startup.s          厂商启动文件（栈 1 KB，无堆）
```

---

## 10. 修改时的同步点

- **改分区/大小**：先改 `Bootloader/Include/bl_layout.h`（自检会拦截非法组合），再同步 `Bootloader/MDK/2088BL.uvprojx` 的 IROM、`App/MDK/2088.uvprojx` 与 `App/MDK/2088_ST7567.uvprojx` 的 `<Cpu>`/`IROM`/`OCR_RVCT4` 以及两份 `eide.yml` 的 `startAddr`/`mem.size`。
- **改协议**（帧格式、命令、状态码）：递增 `bl_proto.h` 的 `BL_PROTO_VERSION`（当前 v3），同步 `tools/bl_flash.py`。DATA 负载上限 `BL_FRAME_MAX_PAYLOAD`（128）与两端的块序号语义必须一致。
- **镜像加密密钥**：`chacha20.c` 的 `s_key/s_nonce` ↔ 上位机 `DEFAULT_UPDATE_KEY/DEFAULT_UPDATE_NONCE`，换钥两端同步并重烧 Bootloader（上位机可用 `--key` 临时覆盖）。
- **改波特率**：改 `bl_uart.h` 的 `BL_UART_BAUD`，重新编译 Bootloader，上位机加 `--baud`。
- Bootloader 源码新增文件只需登记 `2088BL.uvprojx`（BL 只有 Keil 工程，没有 EIDE 工程）。
- 记录结构 `bl_record_t` 固定 16 字节（有编译期断言）；改动要同时改 `bl_flash.c`、本文件与 `tools/bl_flash.py` 无直接依赖（工具只传 length/CRC32 给 END，由设备写记录）。
- **握手字/魔数**：`BL_HANDSHAKE_ADDR` / `BL_HANDSHAKE_MAGIC` 定义在 `bl_layout.h`，应用 `App/User/app_modbus.c` 也直接 include 它，两边自动同步；改地址要同步应用 RAM 预留（`App/MDK/2088.uvprojx`、`App/MDK/2088_ST7567.uvprojx` 与两份 `eide.yml` 的 IRAM 大小，及 `bl_layout_check_handshake_ram_end` 自检）。

---

## 11. 已知限制

- 升级模式下无显示、无日志；按键进入或镜像已失效时没有超时退出，需主机命令或断电复位；只有 485 指令进入（且镜像仍有效）才会在空闲 60 s 后自动回应用（非 PING 帧才刷新空闲计时，PING 保活不阻止回应用）。
- 看门狗：复位后由 Bootloader 先开 IWDG（约 4.1 s），升级模式主循环喂狗；应用启动后会再次 `iwdg_init()` 并由空闲线程继续喂狗。
- 仅有 CRC32 完整性校验（协议 v3 DATA 做 ChaCha20 流加密传输，但无签名/HMAC 鉴权，也不主动拒收明文帧、靠 END CRC32 与向量表兜底），不防恶意伪造固件。
- 单槽：升级失败停升级模式，不能回退旧版本。
- “首次烧录采纳”只认整页空白的记录页；若 J-Link 下载应用被中途打断且向量表恰好合理，可能采纳不完整镜像（仅影响开发调试场景，量产用 Bootloader 流程刷写）。
- CH340 类 USB-RS485 适配器对 264 B 以上的长帧会在中部插入杂散字节（实测确定性复现），这是协议 v2 用 128 B 块的原因；换其它适配器也不建议放宽负载上限，除非重新验证。
- 镜像加密（协议 v3）只保护升级文件与传输线两段：已售设备的 Flash 保护需产线开 RDP 1 级（当前未开）；防伪造固件需 HMAC/签名（未实现）；固定密钥+nonce 的定位是“防拿文件直接反编译”，不是密码学级机密性。
