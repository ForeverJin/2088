# 2088 上位机（Tauri 2）

RS485 固件升级工具。协议实现与 `tools/bl_flash.py` 一一对应（帧格式、超时重发、
会话恢复、ChaCha20 加密），协议/分区/流程见 [Bootloader/README.md](../Bootloader/README.md)。

## 环境要求

- Node.js LTS（含 npm）
- Rust stable（MSVC 工具链，Windows 上需 WebView2，Win10/11 一般自带）
- 本机 Keil 编译产物：`App/MDK/Objects/2088.hex`（或任意基址为 0x08002000 的 .hex/.bin）

## 开发与构建

```bash
cd host
npm install
npm run tauri dev      # 开发调试
npm run tauri build    # 打包 NSIS 安装包（host/src-tauri/target/release/bundle/）
```

> 首次拉取 crates 依赖需要本地代理（本机 Clash 混合端口 7897）：
> `HTTPS_PROXY=http://127.0.0.1:7897 cargo build`；
> `host/src-tauri/.cargo/config.toml` 已关闭 schannel 吊销检查（本机 CRL 不可达）。

Rust 侧单元测试（协议黄金向量，无需设备）：

```bash
cd host/src-tauri
cargo test
```

## 界面操作

界面为「左连接设置 / 右升级主区」两栏布局；连接参数就是**应用侧**参数
（串口、应用波特率默认 9600、从站地址默认 1）。

1. 选串口 → 点「检测设备」：同时探测应用在线状态（Modbus 读版本寄存器）和
   Bootloader 是否可达（升级波特率 PING），顶栏显示两个状态灯。
2. 选固件 `.hex` / `.bin`（HEX 基址必须 `0x08002000`）。
3. 点「开始升级」即可，**波特率全自动切换**：
   - 升级波特率（默认 115200）PING 无应答 → 按应用波特率发进入指令（写 0x0022=0x5AA5）
     → 切升级波特率刷写 → END 后设备复位回应用 → 程序自动确认应用重新在线；
   - 设备本来就在升级模式（如 KEY2+KEY3 上电、镜像损坏）时直接刷写，无需应用在线。
4. 升级中可「取消」（设备停留在升级模式，可重新刷写，或点「复位设备」返回旧固件——
   前提是旧镜像仍完整）；「进入升级模式」「复位设备」是手动辅助按钮。
5. 「高级选项」里可改升级波特率（Bootloader 重编译为 9600 时用）和自定义密钥。

## 与命令行工具的对应

| 界面 | bl_flash.py / modbus_test.py |
|---|---|
| 检测设备 | `bl_flash.py --ping` |
| 进入升级模式 | `modbus_test.py --bootloader` |
| 开始升级 | `bl_flash.py flash 固件.hex` |
| 复位设备 | `bl_flash.py --reboot` |
| 自定义密钥 | `bl_flash.py --key` |

## 目录

```
host/
├── src/                  Vue 3 前端（单页）
├── src-tauri/src/
│   ├── proto.rs          帧编解码、CRC16、状态码
│   ├── crypto.rs         ChaCha20 流加密（内置密钥/nonce）
│   ├── image.rs          Intel HEX / BIN 加载
│   ├── link.rs           串口一问一答 + 重发
│   ├── flash.rs          PING/BEGIN/DATA/END 会话 + 进度事件
│   ├── modbus.rs         FC06 写单寄存器（进入升级模式）
│   └── commands.rs       Tauri 命令层（后台线程 + Channel 进度）
└── scripts/make_icon.py  生成图标源图（stdlib PNG 编码）
```

## 常见问题

- **PING 无应答**：确认设备已进升级模式、串口/波特率/RS485 接线（A/B）正确、
  没有其它程序占用串口。
- **CH340 适配器**：协议 v3 已把 DATA 块限为 128 B 规避其长帧插字节问题，
  不要尝试放宽负载上限。
- **换密钥**：须与 `Bootloader/Source/chacha20.c` 的 `s_key/s_nonce` 一致，并重烧 Bootloader；
  界面「自定义密钥」仅临时覆盖镜像流密钥。
