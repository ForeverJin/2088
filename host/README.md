# 2088 上位机（Tauri 2）

RS485 固件升级工具：接受厂商提供的 `.enc` 固件升级包，自动完成设备复位、
波特率切换与刷写校验。协议实现与 `tools/bl_flash.py` 一致，协议/分区/流程见
[Bootloader/README.md](../Bootloader/README.md)。

## 环境要求

- Node.js LTS（含 npm）
- Rust stable（MSVC 工具链，Windows 上需 WebView2，Win10/11 一般自带）
- 升级固件：厂商提供的 `2088_app.enc` 固件升级包（随固件版本一起发放）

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

界面为「左设备 / 右升级主区」两栏布局。用户视角只有"设备"一个概念——
应用固件 / Bootloader、波特率切换都是内部细节，不出现在界面文案里。

1. 选串口（下拉显示 USB 设备描述，自动优先选中 CH340）→ 点「连接设备」。
   程序自动识别设备状态：正常运行的固件（Modbus 读版本寄存器）或等待升级
   （升级波特率 PING），顶栏显示「已连接 · 固件 v1.0」或「已连接 · 等待升级」。
   连接后每 3 秒保活轮询，失联自动显示未连接。
2. 选固件升级包 `2088_app.enc`（厂商随固件版本发放）。
3. 点「开始升级」，全程无需任何手动准备：
   - 设备在正常固件 → 程序发升级指令让它复位 → 自动切升级波特率刷写
     → 结束后设备复位回固件 → 程序自动恢复连接（状态灯回到"固件 vX.Y"）；
   - 设备已在等待升级（KEY2+KEY3 上电、镜像损坏）→ 直接刷写。
4. 升级中可「取消」（设备停留在升级模式且仍显示已连接，可直接重新刷写，
   或用高级选项里的「复位 Bootloader」返回旧固件——前提是旧镜像仍完整）。
5. 「高级选项」：升级波特率（Bootloader 重编译为 9600 时改）、
   调试按钮（手动发升级指令 / 复位 Bootloader——REBOOT 命令仅升级模式下有应答）。

## 与命令行工具的对应

| 界面 | bl_flash.py / modbus_test.py |
|---|---|
| 检测设备 | `bl_flash.py --ping` |
| 进入升级模式 | `modbus_test.py --bootloader` |
| 开始升级 | `bl_flash.py flash 2088_app.enc` |
| 复位设备 | `bl_flash.py --reboot` |

## 目录

```
host/
├── src/                  Vue 3 前端（单页）
├── src-tauri/src/
│   ├── proto.rs          帧编解码、CRC16、状态码
│   ├── image.rs          升级包（.enc）加载与校验
│   ├── link.rs           串口一问一答 + 重发
│   ├── flash.rs          PING/BEGIN/DATA/END 会话 + 进度事件
│   ├── modbus.rs         FC06 写单寄存器（进入升级模式）
│   └── commands.rs       Tauri 命令层（后台线程 + Channel 进度）
└── scripts/make_icon.py  生成图标源图（stdlib PNG 编码）
```

## 常见问题

- **PING 无应答**：确认设备已进升级模式、串口/波特率/RS485 接线（A/B）正确、
  没有其它程序占用串口。
- **CH340 适配器**：协议已把 DATA 块限为 128 B 规避其长帧插字节问题，
  不要尝试放宽负载上限。
- **固件升级包与固件版本配套**：请始终使用厂商随固件版本发放的 `.enc` 包；
  包与设备不配套时升级会在提交校验处被拒绝并提示，设备保持原固件运行。
