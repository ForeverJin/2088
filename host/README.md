# 2088 上位机（Tauri 2）

RS485 固件升级工具：使用厂商提供的 `.enc` 固件升级包，自动完成设备模式切换、
波特率切换、写入校验与升级后重连。

## 环境要求

- Node.js LTS（含 npm）
- Rust stable（MSVC 工具链，Windows 上需 WebView2，Win10/11 一般自带）
- 升级包：厂商随固件版本一起发放的 `2088_app.enc`（发布脚本产出的 `release/<目录>/customer/` 目录中即含升级包与升级说明；该目录可直接整体交付客户）

## 开发与构建

```bash
cd host
npm install
npm run tauri dev      # 开发调试（开发模式下才显示未完成的预览标签页）
npm run typecheck      # vue-tsc 严格类型检查
npm run build          # 前端类型检查 + 生产构建（等价于 tauri build 的 beforeBuildCommand）
npm run tauri build    # 打包 NSIS 安装包（host/src-tauri/target/release/bundle/nsis/）
npm run release        # 发版：构建 + 签名 + 生成 latest.json（详见「软件自升级」）
```

> 首次拉取 crates 依赖需要本地代理（本机 Clash 混合端口 7897）：
> `HTTPS_PROXY=http://127.0.0.1:7897 cargo build`；
> `host/src-tauri/.cargo/config.toml` 已关闭 schannel 吊销检查（本机 CRL 不可达）。
>
> 开启升级包签名（`createUpdaterArtifacts`）后，单独跑 `npm run tauri build` 也需要签名环境：
> `TAURI_SIGNING_PRIVATE_KEY=$(cat keys/2088host.key) npm run tauri build`（key 无密码，也要给
> `TAURI_SIGNING_PRIVATE_KEY_PASSWORD=""` 空值，否则 CLI 会停下来等输入），或直接用 `npm run release`。

Rust 侧单元测试（协议黄金向量、升级包头边界、Modbus 异常帧等，无需设备）：

```bash
cd host/src-tauri
cargo test --all-targets
```

崩溃排障：release 版本没有控制台窗口；若发生 Rust panic，程序会自动把 panic 位置与
调用栈追加写入 exe 同目录的 `crash.log`（目录不可写时写到系统临时目录 `2088_host_crash.log`）。
重定向 stdout/stderr 抓不到时看这两个文件即可。

## 软件自升级

上位机自带版本自升级（`tauri-plugin-updater`）：顶栏右侧显示软件版本号，点「检查更新」向
`plugins.updater.endpoints`（见 `src-tauri/tauri.conf.json`）请求版本信息；发现新版本后弹窗确认，
下载完成先校验数字签名再自动安装，安装期间程序会关闭，安装器完成后自动重新打开。
固件升级或设备复位进行中不允许安装新版本，避免打断设备操作。

发布一个新版本的流程：

1. 把三处版本号改成同一个值（发版脚本会校验）：`package.json`、`src-tauri/Cargo.toml`、
   `src-tauri/tauri.conf.json`。
2. 在 `host/` 下执行 `npm run release "更新说明"`（说明文字会显示在升级确认弹窗里）。脚本完成
   构建并用 `keys/2088host.key` 签名，在 `src-tauri/target/release/bundle/nsis/` 下产出
   `latest.json` 与 `2088Host_<版本>_x64-setup.exe`。
3. 把这两个文件上传到更新服务器上 endpoints 地址对应的目录（当前为 `https://dtu.yeyushi.com/2088host/`，
   任意静态文件托管均可），发布即完成。`.sig` 签名内容已写入 `latest.json`，不需要单独上传；
   不要手工修改 `latest.json`（签名与版本号必须一一对应）。

签名私钥的保管：`keys/2088host.key` 是升级包签名私钥，泄露后任何人都能伪造升级包，丢失后已
装出去的版本将永远收不到新版本（只能换新私钥并逐台人工重装）。该文件已通过 `host/.gitattributes`
禁止行尾转换，任何字节变动都会破坏验签；仓库若对外公开，应改为用 `TAURI_SIGNING_PRIVATE_KEY`
环境变量提供、不落入仓库。

注意：0.1.0 及更早的安装不带自升级能力，首个可自升级版本需要人工分发一次（直接安装 0.2.0
安装包）作为种子，之后的版本都能通过「检查更新」升级。

## 界面操作

界面为「左设备栏 / 右升级区 + 底部日志条」布局，正式版本只显示「固件升级」功能页。
顶栏右侧为软件版本号与「检查更新」入口（详见「软件自升级」）。
主流程只围绕“设备”和“固件升级包”表述，内部工作细节由程序自动处理（「高级选项」折叠区内保留给调试人员的手动指令按钮）。

1. 选串口（下拉显示 USB 设备描述，自动优先选中 CH340；端口消失时需点「刷新」重枚举）→
   波特率（默认 9600）→ 设备地址（1~247，默认 1）→ 点「连接设备」。
   程序自动识别设备状态：正常运行的固件（顶栏「已连接 · 固件 vX.Y」）或等待升级
   （顶栏「已连接 · 等待升级」）。连接后每 3 秒保活轮询（连续 2 次探测不到才判失联，避免单次总线抖动或设备重启瞬间误报断线）；若设备从等待升级自动回到正常固件
   （或由外部指令进入等待升级），界面会自动跟随更新显示。
2. 选升级包 `2088_app.enc`（点击升级包选择区或直接拖入窗口）。选文件时会在本地预检文件格式
   和长度，改名文件、残缺文件或超大文件会在选择区下方直接给出提示（已选的有效升级包会被保留），
   不会惊动设备；通过预检后文件卡片显示「文件检查通过」。重选同一文件也会重新读取最新内容。
3. 点「开始升级」，全程无需手动切波特率：
   - 设备在正常固件 → 程序自动发升级指令让它进入升级 → 写入 → 提交校验 → 设备重启 → 程序自动恢复连接；
   - 设备已在等待升级（KEY2+KEY3 上电、固件未完成更新等）→ 直接写入；
   - 写入前还会核对设备升级环境兼容版本与可用容量，不兼容时在写入前中止，不擦写设备；
   - 升级区顶部有「连接设备 → 选择升级包 → 开始升级」步骤引导；升级中显示「准备写入 / 写入数据 / 校验提交 /
     完成」阶段进度，结束后保留结果横幅（成功 / 取消 / 失败），日志按级别着色并支持一键复制；
   - 结束后程序会在最长 15 秒窗口内重试等待设备重启并恢复连接（覆盖传感器异常导致的慢启动）；
     若仍未检测到设备，日志会提示手动点「连接设备」。
4. 「复位设备」（左侧按钮，设备处于正常固件时可用）：软复位设备并在后端等待其重启完成
   （最长约 15 秒）后自动返回连接结果。需当前固件支持动作寄存器 `0x0023`。
5. 升级中点「取消」：
   - 若尚未写入任何数据，设备固件未被改动；
   - 若已写入部分数据，设备需要重新完成一次完整升级才能正常使用，界面日志会明确提示，直接重新点「开始升级」即可；
   - 进入最后「校验提交」阶段后不再响应中途取消（避免设备已提交成功、上位机却报取消的误判）。
6. 「高级选项」（调试人员用）：
   - 升级波特率：默认 115200（设备升级固件改编译为其它波特率时才需修改）；
   - 「发送升级指令」：手动让正常运行的应用复位进入等待升级状态，随后软件自动重连识别；
   - 「复位 Bootloader」：发送升级引导层的 REBOOT 命令（仅在等待升级状态下有应答），
     旧固件仍完整时重启回旧固件，否则继续停在等待升级；发送后软件自动重连识别。

## 与命令行工具的对应

| 界面按钮/功能 | 对应命令行（内部工具） |
|---|---|
| 连接设备（自动识别两种状态） | Modbus 读版本 `0x0000`（对应 `modbus_test.py` 读版本）或 `bl_flash.py --port COMx --ping` |
| 开始升级（选 `2088_app.enc`） | `python tools/bl_flash.py --port COMx flash 2088_app.enc`（仅刷写，不自动进升级模式） |
| 复位设备（Modbus `0x0023` 软复位） | `python tools/modbus_test.py --port COMx --reset` |
| 发送升级指令（高级选项，Modbus `0x0022`） | `python tools/modbus_test.py --port COMx --bootloader` |
| 复位 Bootloader（高级选项，升级引导 REBOOT） | `python tools/bl_flash.py --port COMx --reboot` |

## 并发与安全设计要点（给维护者）

- **串口互斥**：`AppState.port_lock` 串行化所有串口打开与收发，避免后台 3s 保活轮询与手动连接/复位
  同时打开同一 COM 口导致“拒绝访问”或帧交错；`device` 锁只用于瞬间读写连接快照，不跨串口 I/O 持有。
  `device_status` 用 `try_lock` 抢端口锁，端口正被其它操作占用时直接返回缓存视图，不误报“连接丢失”。
- **会话互斥**：刷写期间 `busy=true`，其它连接/复位命令一律拒绝；工作线程有 panic 兜底与 RAII 守卫，
  任何异常退出都会复位 `busy` 并发出终结事件，不会把界面永久卡在“升级中…”。
- **禁止广播地址**：Modbus 站地址强制 `1..=247`（`addr=0` 广播会在多机总线上同时触发所有设备，且 Bootloader
  帧协议本身无站地址概念，多机在线会撞车）。升级请单台直连。
- **60 秒空闲自动回应用的配合**：仅经 `0x0022` 指令进入升级且尚未写过应用页时，固件 Bootloader 设计了
  60 秒无有效升级帧自动回正常固件的机制。Bootloader 侧已改为 **PING 在线探测不刷新该空闲计时**
  （需用 J-Link 烧录新版 `2088BL.hex` 后生效），因此上位机保活 PING 不会把误触进升级的设备永久挂在等待升级状态。
  在旧版 Bootloader 上，只要升级还没写页而进入等待，断电重启即可立刻回旧固件。

## 目录

```
host/
├── src/                  Vue 3 前端（App.vue 界面 + Icon.vue 内置矢量图标 + style.css）
├── src-tauri/src/
│   ├── proto.rs          帧编解码、CRC16、状态码
│   ├── image.rs          固件升级包（.enc）头解析与本地预检
│   ├── link.rs           串口一问一答 + 重发 + 可取消等待
│   ├── flash.rs          握手 / 准备 / 写数据 / 提交会话与进度事件
│   ├── modbus.rs         FC03 读寄存器、FC06 写寄存器、异常帧解析、站地址校验
│   └── commands.rs       Tauri 命令层（连接状态机、串口互斥、重连重试、后台刷写线程）
├── src-tauri/installer/  安装/卸载界面品牌位图（sidebar.bmp 164×314、header.bmp 150×57）
├── src-tauri/installer-hooks.nsh  NSIS 安装器钩子（界面配色/字体/底部文字、桌面快捷方式）
├── keys/                 升级包签名私钥/公钥（2088host.key[.pub]，勿改动内容与行尾）
└── scripts/              make_icon.py / make_installer_images.py 生成图源位图；release.mjs 发版（构建+签名+latest.json）
```

应用图标源图为 `app-icon.png`（蓝渐变圆角底 + 白色芯片 + 上升箭头）。改动 `make_icon.py` 后在 `host/` 下依次执行
`python scripts/make_icon.py app-icon.png` 与 `npx tauri icon app-icon.png` 即可重新生成 `src-tauri/icons/` 全套图标；
重新编译 `tauri dev` / `tauri build` 后窗口、任务栏与安装包会使用新图标（界面左上角 Logo 同步使用同一矢量造型）。

安装/卸载引导界面使用中文优先（`languages: ["SimpChinese", "English"]`）、内嵌 WebView2 引导程序（无网环境也能装运行时引导器）、
安装/卸载器图标统一使用 `icons/icon.ico`，欢迎页/完成页左侧为 `installer/sidebar.bmp`，各内页右上为 `installer/header.bmp`，
安装后默认创建桌面快捷方式（完成页不再重复显示勾选框）。这些均在 `src-tauri/tauri.conf.json` 的 `bundle.windows.nsis` 与
`src-tauri/installer-hooks.nsh` 中配置。更换品牌色或造型后，在 `host/` 下执行 `py -3 scripts/make_installer_images.py`
（需 Pillow）重新生成两张 BMP，再运行 `npm run tauri build` 即可生效。

## 常见问题

- **升级失败或报错「设备无应答 / 提交校验未通过」**：先检查串口是否被其它软件占用、RS485 A/B 接线和设备供电；
  若报错为提交校验未通过，说明升级包不适用于本设备或内容不符，设备处于等待升级状态，重新选择正确的
  `2088_app.enc` 再点「开始升级」即可恢复（不会损坏设备的重刷能力）。
- **选包后提示文件无效或不完整**：确认文件后缀是 `.enc` 且来自厂商随版本发放的发布包，没有被改名或下载不完整。
- **旧固件点「复位设备」提示不支持**：远程复位 `0x0023` 需要较新版本固件支持；老固件可用断电重启，或在等待升级状态下用高级选项的「复位 Bootloader」。
- **USB 转串口模块限制**：协议把单次写入块限为 128 B 以兼容 CH340 类模块的长帧稳定性，修改协议代码时不要随意放宽负载上限。
