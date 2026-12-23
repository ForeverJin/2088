//! Tauri 命令层：设备连接状态机 + 刷写。
//! 用户视角只有“设备”一个概念：连接（自动识别设备当前状态）、保活、升级。
//! 界面主流程文案不出现加密/密文/Bootloader 等内部词（高级调试项除外）。
//!
//! 并发与锁纪律（重要，修改时遵守）：
//! 1. `port_lock` 串行化所有串口打开/收发；`device` 锁只在瞬间读写 Option，绝不跨串口 I/O 持有。
//! 2. 锁顺序固定为 `port_lock` → `device`；任何函数不得在持 `device` 锁时再去拿 `port_lock`。
//! 3. `device_status` 用 `try_lock()` 拿 `port_lock`：端口正被其它命令占用时直接返回缓存视图，不排队抢串口。
//! 4. 每次新连接分配递增 `id`；后台探测回写前核对 `id` 未变，防止慢轮询覆盖新连接或复活已断开连接。
//! 5. `busy` 为 true（刷写会话期间）时，所有动作/连接命令一律拒绝，且会话线程对 panic 有兜底。

use crate::flash::{self, FlashEvent, WriteError};
use crate::image;
use crate::link::Link;
use crate::modbus;
use crate::proto::{status_text, CMD_REBOOT, ST_OK};
use serde::{Deserialize, Serialize};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, TryLockError};
use std::time::{Duration, Instant};
use tauri::ipc::Channel;
use tauri::State;

pub struct AppState {
    pub cancel: Arc<AtomicBool>,
    pub busy: Arc<AtomicBool>,
    pub port_lock: Arc<Mutex<()>>,
    pub device: Arc<Mutex<Option<StoredDevice>>>,
    pub next_conn_id: Arc<AtomicU64>,
}

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// RAII 守卫：即使工作线程 panic，busy 也必被复位
struct BusyResetGuard(Arc<AtomicBool>);

impl Drop for BusyResetGuard {
    fn drop(&mut self) {
        self.0.store(false, Ordering::SeqCst);
    }
}

/// 设备当前所处的固件状态（内部概念，UI 只按它决定文案）
#[derive(Debug, Clone)]
pub enum DeviceKind {
    /// 正常运行应用固件（Modbus 可应答）
    App { version: u16 },
    /// 停在升级模式（Bootloader PING 可应答）
    Upgrade { proto_ver: u8, slot_pages: u16 },
}

#[derive(Debug, Clone)]
pub struct StoredDevice {
    pub id: u64,
    pub port: String,
    pub app_baud: u32,
    pub bl_baud: u32,
    pub addr: u8,
    pub kind: DeviceKind,
    /// 连续保活探测失败次数：>=2 才判失联（吸收单次总线干扰与设备重启窗口）
    pub misses: u8,
}

/// 推给前端/返回给前端的设备状态视图
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DeviceView {
    pub connected: bool,
    pub busy: bool,
    pub port: Option<String>,
    pub app_baud: Option<u32>,
    pub addr: Option<u8>,
    /// "app" | "upgrade"
    pub mode: Option<&'static str>,
    pub version: Option<u16>,
    pub proto_ver: Option<u8>,
    pub slot_pages: Option<u16>,
}

impl DeviceView {
    fn disconnected(busy: bool) -> DeviceView {
        DeviceView {
            connected: false,
            busy,
            port: None,
            app_baud: None,
            addr: None,
            mode: None,
            version: None,
            proto_ver: None,
            slot_pages: None,
        }
    }
}

impl StoredDevice {
    fn view(&self) -> DeviceView {
        let (mode, version, proto_ver, slot_pages) = match &self.kind {
            DeviceKind::App { version } => ("app", Some(*version), None, None),
            DeviceKind::Upgrade {
                proto_ver,
                slot_pages,
            } => ("upgrade", None, Some(*proto_ver), Some(*slot_pages)),
        };
        DeviceView {
            connected: true,
            busy: false,
            port: Some(self.port.clone()),
            app_baud: Some(self.app_baud),
            addr: Some(self.addr),
            mode: Some(mode),
            version,
            proto_ver,
            slot_pages,
        }
    }
}

fn next_id(id_gen: &AtomicU64) -> u64 {
    id_gen.fetch_add(1, Ordering::SeqCst)
}

// ── 串口探测原语（调用方必须已持有 port_lock，内部不再重复加锁） ──

fn read_app_version(port: &str, app_baud: u32, addr: u8) -> Option<u16> {
    modbus::read_holding_registers(port, app_baud, addr, 0x0000, 1)
        .ok()
        .and_then(|regs| regs.first().copied())
}

fn ping_bl(port: &str, bl_baud: u32) -> Option<flash::PingInfo> {
    Link::open(port, bl_baud)
        .ok()
        .and_then(|mut l| flash::ping_probe(&mut l).ok())
}

fn app_device(id_gen: &AtomicU64, port: &str, app_baud: u32, bl_baud: u32, addr: u8, version: u16) -> StoredDevice {
    StoredDevice {
        id: next_id(id_gen),
        port: port.into(),
        app_baud,
        bl_baud,
        addr,
        kind: DeviceKind::App { version },
        misses: 0,
    }
}

fn upgrade_device(
    id_gen: &AtomicU64,
    port: &str,
    app_baud: u32,
    bl_baud: u32,
    addr: u8,
    info: flash::PingInfo,
) -> StoredDevice {
    StoredDevice {
        id: next_id(id_gen),
        port: port.into(),
        app_baud,
        bl_baud,
        addr,
        kind: DeviceKind::Upgrade {
            proto_ver: info.proto_ver,
            slot_pages: info.slot_pages,
        },
        misses: 0,
    }
}

/// 有限时间重试探测：Modbus 优先；超过 bl_after 还没应答 Modbus 才穿插升级模式 PING（避免 1s PING 拖慢应用探测）。
/// 覆盖应用正常启动（<1s）与传感器异常导致的慢启动（最长约 10s）以及设备已停在升级模式的情况。
fn reconnect_with_retry(
    id_gen: &AtomicU64,
    port: &str,
    app_baud: u32,
    bl_baud: u32,
    addr: u8,
    budget: Duration,
    bl_after: Duration,
) -> Option<StoredDevice> {
    let t0 = Instant::now();
    while t0.elapsed() < budget {
        if let Some(v) = read_app_version(port, app_baud, addr) {
            return Some(app_device(id_gen, port, app_baud, bl_baud, addr, v));
        }
        if t0.elapsed() >= bl_after {
            if let Some(info) = ping_bl(port, bl_baud) {
                return Some(upgrade_device(id_gen, port, app_baud, bl_baud, addr, info));
            }
        }
        if t0.elapsed() >= budget {
            break;
        }
        std::thread::sleep(Duration::from_millis(150));
    }
    None
}

/// 手动点「连接设备」：先立即双探测一次，未找到再给 5s 短窗口覆盖刚上电正在启动的设备
fn probe_for_connect(
    id_gen: &AtomicU64,
    port: &str,
    app_baud: u32,
    bl_baud: u32,
    addr: u8,
) -> Option<StoredDevice> {
    if let Some(v) = read_app_version(port, app_baud, addr) {
        return Some(app_device(id_gen, port, app_baud, bl_baud, addr, v));
    }
    if let Some(info) = ping_bl(port, bl_baud) {
        return Some(upgrade_device(id_gen, port, app_baud, bl_baud, addr, info));
    }
    reconnect_with_retry(
        id_gen,
        port,
        app_baud,
        bl_baud,
        addr,
        Duration::from_secs(5),
        Duration::from_millis(500),
    )
}

#[derive(Debug, Serialize)]
pub struct PortInfo {
    pub name: String,
    pub description: String,
}

#[tauri::command]
pub async fn list_ports() -> Result<Vec<PortInfo>, String> {
    tauri::async_runtime::spawn_blocking(|| {
        let ports = serialport::available_ports().map_err(|e| format!("枚举串口失败：{e}"))?;
        Ok(ports
            .into_iter()
            .map(|p| {
                let description = match p.port_type {
                    serialport::SerialPortType::UsbPort(info) => {
                        // Windows 的 product 常自带 "(COMx)"，避免与端口名重复显示
                        let product = info
                            .product
                            .map(|s| s.replace(&format!(" ({})", p.port_name), ""))
                            .unwrap_or_else(|| "USB 串口".into());
                        format!("{product} ({:04X}:{:04X})", info.vid, info.pid)
                    }
                    serialport::SerialPortType::PciPort => "PCI 串口".into(),
                    serialport::SerialPortType::BluetoothPort => "蓝牙串口".into(),
                    serialport::SerialPortType::Unknown => "系统串口".into(),
                };
                PortInfo {
                    name: p.port_name,
                    description,
                }
            })
            .collect::<Vec<PortInfo>>())
    })
    .await
    .map_err(|e| format!("枚举串口失败：{e}"))?
}

/// 连接设备：自动识别设备当前状态（正常固件 / 等待升级）
#[tauri::command]
pub async fn connect_device(
    port: String,
    app_baud: Option<u32>,
    bl_baud: Option<u32>,
    addr: Option<u8>,
    state: State<'_, AppState>,
) -> Result<DeviceView, String> {
    if state.busy.load(Ordering::SeqCst) {
        return Err("升级进行中，无法执行连接操作".into());
    }
    if port.trim().is_empty() {
        return Err("请先选择串口".into());
    }
    let app_baud = app_baud.unwrap_or(9600);
    let bl_baud = bl_baud.unwrap_or(115200);
    let addr = addr.unwrap_or(1);
    modbus::validate_slave_addr(addr).map_err(|e| e.to_string())?;

    let device = state.device.clone();
    let port_lock = state.port_lock.clone();
    let busy = state.busy.clone();
    let id_gen = state.next_conn_id.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let _port_guard = lock(&port_lock);
        if busy.load(Ordering::SeqCst) {
            return Err("升级进行中，无法执行连接操作".into());
        }
        let dev = probe_for_connect(&id_gen, &port, app_baud, bl_baud, addr).ok_or_else(|| {
            "设备无应答：请检查串口是否被其它程序占用、波特率与设备地址是否正确、RS485 A/B 接线与设备供电".to_string()
        })?;
        let view = dev.view();
        // 若探测期间有刷写任务开始，不覆盖其设备状态
        if !busy.load(Ordering::SeqCst) {
            *lock(&device) = Some(dev);
        }
        Ok(view)
    })
    .await
    .map_err(|e| format!("连接任务异常：{e}"))?
}

#[tauri::command]
pub async fn disconnect_device(state: State<'_, AppState>) -> Result<(), String> {
    // 不拿 port_lock、不做 I/O，立即返回；在途 device_status 靠 id 校验不会复活该连接
    *lock(&state.device) = None;
    Ok(())
}

/// 查询设备状态并保活：无竞争地探测串口；端口忙时直接回缓存状态（不误报断线）。
/// 设备在升级模式与正常固件之间切换（如 60s 空闲自动回应用）时自动跟随切换显示。
#[tauri::command]
pub async fn device_status(state: State<'_, AppState>) -> Result<DeviceView, String> {
    let busy = state.busy.clone();
    let device = state.device.clone();
    let port_lock = state.port_lock.clone();
    tauri::async_runtime::spawn_blocking(move || {
        if busy.load(Ordering::SeqCst) {
            return Ok(DeviceView::disconnected(true));
        }
        let snapshot = lock(&device).clone();
        let Some(mut dev) = snapshot else {
            return Ok(DeviceView::disconnected(false));
        };

        let port_guard = match port_lock.try_lock() {
            Ok(g) => g,
            Err(TryLockError::WouldBlock) => return Ok(dev.view()),
            Err(TryLockError::Poisoned(e)) => e.into_inner(),
        };
        if busy.load(Ordering::SeqCst) {
            drop(port_guard);
            return Ok(DeviceView::disconnected(true));
        }

        let alive = match &dev.kind {
            DeviceKind::App { .. } => {
                if let Some(v) = read_app_version(&dev.port, dev.app_baud, dev.addr) {
                    dev.kind = DeviceKind::App { version: v };
                    true
                } else if let Some(info) = ping_bl(&dev.port, dev.bl_baud) {
                    // 设备在其它途径下进入了升级模式，跟随更新
                    dev.kind = DeviceKind::Upgrade {
                        proto_ver: info.proto_ver,
                        slot_pages: info.slot_pages,
                    };
                    true
                } else {
                    false
                }
            }
            DeviceKind::Upgrade { .. } => {
                if let Some(info) = ping_bl(&dev.port, dev.bl_baud) {
                    dev.kind = DeviceKind::Upgrade {
                        proto_ver: info.proto_ver,
                        slot_pages: info.slot_pages,
                    };
                    true
                } else if let Some(v) = read_app_version(&dev.port, dev.app_baud, dev.addr) {
                    // 例如空闲超时自动回到正常固件
                    dev.kind = DeviceKind::App { version: v };
                    true
                } else {
                    false
                }
            }
        };
        // id 保持不变：保活只是刷新现有连接，不换发 id
        let mut guard = lock(&device);
        let current_is_same = guard.as_ref().map(|d| d.id) == Some(dev.id);
        if alive {
            dev.misses = 0;
            if current_is_same {
                *guard = Some(dev.clone());
            }
            if let Some(cur) = guard.as_ref() {
                Ok(cur.view())
            } else {
                Ok(DeviceView::disconnected(false))
            }
        } else {
            dev.misses = dev.misses.saturating_add(1);
            if dev.misses < 2 {
                // 第一次失联先保留连接（设备可能正在 60s 空闲回应用重启中），下一轮再确认
                if current_is_same {
                    *guard = Some(dev.clone());
                }
                if let Some(cur) = guard.as_ref() {
                    Ok(cur.view())
                } else {
                    Ok(DeviceView::disconnected(false))
                }
            } else if current_is_same {
                *guard = None;
                Ok(DeviceView::disconnected(false))
            } else if let Some(cur) = guard.as_ref() {
                Ok(cur.view())
            } else {
                Ok(DeviceView::disconnected(false))
            }
        }
    })
    .await
    .map_err(|e| format!("状态查询任务异常：{e}"))?
}

/// 手动让应用复位进升级模式（高级调试用）
#[tauri::command]
pub async fn enter_bootloader(
    port: String,
    app_baud: Option<u32>,
    addr: Option<u8>,
    state: State<'_, AppState>,
) -> Result<(), String> {
    if state.busy.load(Ordering::SeqCst) {
        return Err("升级进行中，无法执行该操作".into());
    }
    let baud = app_baud.unwrap_or(9600);
    let addr = addr.unwrap_or(1);
    modbus::validate_slave_addr(addr).map_err(|e| e.to_string())?;
    let port_lock = state.port_lock.clone();
    let busy = state.busy.clone();
    let device = state.device.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let _port_guard = lock(&port_lock);
        if busy.load(Ordering::SeqCst) {
            return Err("升级进行中，无法执行该操作".into());
        }
        // 已连接时以实际连接参数为准，避免界面残留输入作用到别的口/站地址
        let (target_port, target_baud, target_addr) = match lock(&device).as_ref() {
            Some(d) => {
                if matches!(d.kind, DeviceKind::Upgrade { .. }) {
                    return Err("设备当前已在等待升级，无需再次发送升级指令".into());
                }
                (d.port.clone(), d.app_baud, d.addr)
            }
            None => (port, baud, addr),
        };
        modbus::write_single_register(
            &target_port,
            target_baud,
            target_addr,
            modbus::REG_BOOT_CMD,
            modbus::ACTION_MAGIC,
        )
        .map_err(|e| e.to_string())?;
        *lock(&device) = None;
        Ok(())
    })
    .await
    .map_err(|e| format!("任务异常：{e}"))?
}

/// 软复位设备（动作寄存器 0x0023=0x5AA5）：等待应答、等设备重启完成并自动恢复连接后返回最新 DeviceView
#[tauri::command]
pub async fn reset_device(
    port: String,
    app_baud: Option<u32>,
    addr: Option<u8>,
    state: State<'_, AppState>,
) -> Result<DeviceView, String> {
    if state.busy.load(Ordering::SeqCst) {
        return Err("升级进行中，无法复位设备".into());
    }
    let baud = app_baud.unwrap_or(9600);
    let addr = addr.unwrap_or(1);
    modbus::validate_slave_addr(addr).map_err(|e| e.to_string())?;
    let port_lock = state.port_lock.clone();
    let busy = state.busy.clone();
    let device = state.device.clone();
    let id_gen = state.next_conn_id.clone();

    tauri::async_runtime::spawn_blocking(move || {
        let _port_guard = lock(&port_lock);
        if busy.load(Ordering::SeqCst) {
            return Err("升级进行中，无法复位设备".into());
        }
        let (target_port, target_baud, target_bl_baud, target_addr) =
            match lock(&device).as_ref() {
                Some(d) => (d.port.clone(), d.app_baud, d.bl_baud, d.addr),
                None => (port, baud, 115200, addr),
            };

        if let Err(me) = modbus::write_single_register(
            &target_port,
            target_baud,
            target_addr,
            modbus::REG_RESET_CMD,
            modbus::ACTION_MAGIC,
        ) {
            let msg = if me.is_unsupported() {
                format!("当前固件不支持远程复位功能（{me}）")
            } else if me.is_exception() {
                format!("设备拒绝了复位指令（{me}）")
            } else {
                format!("复位指令未成功（{me}）")
            };
            return Err(msg);
        }

        // 固件在应答后约 20ms 软复位；留出复位时间后在有限窗口内反复探测直到重新连上
        std::thread::sleep(Duration::from_millis(300));
        let reconnected = reconnect_with_retry(
            &id_gen,
            &target_port,
            target_baud,
            target_bl_baud,
            target_addr,
            Duration::from_secs(15),
            Duration::from_secs(3),
        );
        *lock(&device) = reconnected.clone();
        Ok(reconnected
            .map(|d| d.view())
            .unwrap_or_else(|| DeviceView::disconnected(false)))
    })
    .await
    .map_err(|e| format!("复位任务异常：{e}"))?
}

/// 复位 Bootloader（REBOOT 命令，放弃升级；仅升级模式下有应答；高级调试用）
#[tauri::command]
pub async fn reboot_bootloader(
    port: String,
    baud: u32,
    state: State<'_, AppState>,
) -> Result<(), String> {
    if state.busy.load(Ordering::SeqCst) {
        return Err("升级进行中，无法执行复位指令".into());
    }
    let port_lock = state.port_lock.clone();
    let busy = state.busy.clone();
    let device = state.device.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let _port_guard = lock(&port_lock);
        if busy.load(Ordering::SeqCst) {
            return Err("升级进行中，无法执行复位指令".into());
        }
        let mut link = Link::open(&port, baud).map_err(|e| e.to_string())?;
        let (st, _) = link
            .request_retry(CMD_REBOOT, 0, &[], Duration::from_millis(1000), 3, None)
            .map_err(|e| e.to_string())?;
        if st != ST_OK {
            return Err(format!("复位指令执行失败：{}", status_text(st)));
        }
        // 设备随后软复位，可能回到正常固件也可能仍在升级模式；清掉缓存让重连流程重新识别
        *lock(&device) = None;
        Ok(())
    })
    .await
    .map_err(|e| format!("复位任务异常：{e}"))?
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FlashArgs {
    pub port: String,
    /// Bootloader 升级波特率（BL_UART_BAUD，默认 115200）
    pub bl_baud: Option<u32>,
    pub file_name: String,
    /// 固件升级包原始字节（前端读入；仅支持厂商提供的 .enc 升级包）
    pub image: Vec<u8>,
    pub app_baud: Option<u32>,
    pub addr: Option<u8>,
}

/// 升级结果内部错误：区分用户取消与故障
enum FlashFailure {
    Cancelled(String),
    Failed(String),
}

impl From<String> for FlashFailure {
    fn from(s: String) -> Self {
        FlashFailure::Failed(s)
    }
}

impl From<WriteError> for FlashFailure {
    fn from(e: WriteError) -> Self {
        match e {
            WriteError::Cancelled(m) => FlashFailure::Cancelled(m),
            WriteError::Failed(m) => FlashFailure::Failed(m),
        }
    }
}

fn cancelled(cancel: &AtomicBool) -> bool {
    cancel.load(Ordering::Relaxed)
}

/// 可中断 sleep：每 50ms 检查一次取消标志，返回 true 表示被取消
fn sleep_interruptible(dur: Duration, cancel: &AtomicBool) -> bool {
    let deadline = Instant::now() + dur;
    loop {
        if cancelled(cancel) {
            return true;
        }
        let now = Instant::now();
        if now >= deadline {
            return false;
        }
        let step = (deadline - now).min(Duration::from_millis(50));
        std::thread::sleep(step);
    }
}

/// 启动刷写：要求已连接设备；立即返回，结果经 channel 推送。
/// 升级结束后自动等待设备重启并恢复连接，再以终结事件通知前端。
#[tauri::command]
pub async fn flash_firmware(
    args: FlashArgs,
    channel: Channel<FlashEvent>,
    state: State<'_, AppState>,
) -> Result<(), String> {
    if state.busy.swap(true, Ordering::SeqCst) {
        return Err("已有升级任务在进行".into());
    }
    state.cancel.store(false, Ordering::SeqCst);

    let cancel = state.cancel.clone();
    let busy = state.busy.clone();
    let device = state.device.clone();
    let port_lock = state.port_lock.clone();
    let id_gen = state.next_conn_id.clone();

    std::thread::spawn(move || {
        // RAII 兜底：任何路径（含 panic）离开线程都会复位 busy
        let _busy_guard = BusyResetGuard(busy.clone());
        let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            // 整段升级（含重连探测）独占串口，防止其它命令开同一 COM 口导致拒绝访问或帧交错
            let port_guard = lock(&port_lock);
            let Some(dev) = lock(&device).clone() else {
                return (
                    Err(FlashFailure::Failed("请先连接设备".into())),
                    false,
                );
            };

            let result = run_flash(&dev, &args, &channel, &cancel);

            // 结束后设备会重启，在有限时间窗口内重试探测直到恢复连接（不阻塞 cancel）
            let _ = channel.send(FlashEvent::Log {
                message: "正在确认设备状态并恢复连接…".into(),
            });
            std::thread::sleep(Duration::from_millis(500));
            let reconnected = reconnect_with_retry(
                &id_gen,
                &dev.port,
                dev.app_baud,
                dev.bl_baud,
                dev.addr,
                Duration::from_secs(15),
                Duration::from_secs(3),
            );
            *lock(&device) = reconnected.clone();
            let reconnect_ok = reconnected.is_some();
            let log_msg = match &reconnected {
                Some(d) => match &d.kind {
                    DeviceKind::App { version } => {
                        format!("已重新连接设备（固件 v{}.{}）", version >> 8, version & 0xFF)
                    }
                    DeviceKind::Upgrade { .. } => "已重新连接设备（当前等待升级）".into(),
                },
                None => "暂未检测到设备，请稍候手动点击「连接设备」".into(),
            };
            let _ = channel.send(FlashEvent::Log { message: log_msg });
            drop(port_guard);
            (result, reconnect_ok)
        }));

        match outcome {
            Ok((result, _)) => {
                busy.store(false, Ordering::SeqCst);
                match result {
                    Ok((message, elapsed_ms)) => {
                        let _ = channel.send(FlashEvent::Done { message, elapsed_ms });
                    }
                    Err(FlashFailure::Cancelled(message)) => {
                        let _ = channel.send(FlashEvent::Cancelled { message });
                    }
                    Err(FlashFailure::Failed(message)) => {
                        let _ = channel.send(FlashEvent::Error { message });
                    }
                }
            }
            Err(_) => {
                // 极端内部异常：恢复 busy 并通知前端退出“升级中”，避免界面永久卡死
                *lock(&device) = None;
                busy.store(false, Ordering::SeqCst);
                let _ = channel.send(FlashEvent::Error {
                    message: "升级过程异常中断，请重新连接设备后重试".into(),
                });
            }
        }
    });
    Ok(())
}

#[tauri::command]
pub async fn cancel_flash(state: State<'_, AppState>) -> Result<(), String> {
    state.cancel.store(true, Ordering::SeqCst);
    Ok(())
}

/// 执行一次完整升级（调用方已持有 port_lock，且设备当前由本任务独占）
fn run_flash(
    dev: &StoredDevice,
    args: &FlashArgs,
    channel: &Channel<FlashEvent>,
    cancel: &AtomicBool,
) -> Result<(String, u64), FlashFailure> {
    let t0 = Instant::now();
    let emit = |ev: FlashEvent| {
        let _ = channel.send(ev);
    };
    let bl_baud = args.bl_baud.unwrap_or(dev.bl_baud);

    // 所有本地校验都在碰设备之前完成（端口地址、扩展名、文件头、长度、容量）
    modbus::validate_slave_addr(dev.addr).map_err(|e| e.to_string())?;
    if !args.file_name.to_ascii_lowercase().ends_with(".enc") {
        return Err(FlashFailure::Failed("请选择厂商提供的 .enc 固件升级包".into()));
    }
    let enc = image::load_enc(&args.image)?;
    emit(FlashEvent::Log {
        message: format!("已读取固件升级包 {}（{} 字节）", args.file_name, enc.total_len),
    });

    if cancelled(cancel) {
        return Err(FlashFailure::Cancelled("已取消升级，设备未改动".into()));
    }

    // 若设备在正常运行固件：用当前波特率直接发升级指令，让它复位进升级模式
    if let DeviceKind::App { version } = dev.kind {
        emit(FlashEvent::Log {
            message: format!(
                "发送升级指令（当前固件 v{}.{}）…",
                version >> 8,
                version & 0xFF
            ),
        });
        match modbus::write_single_register(
            &dev.port,
            dev.app_baud,
            dev.addr,
            modbus::REG_BOOT_CMD,
            modbus::ACTION_MAGIC,
        ) {
            Ok(()) => emit(FlashEvent::Log {
                message: "设备已确认，正在进入升级…".into(),
            }),
            Err(me) if me.is_exception() => {
                // 设备明确用 Modbus 异常拒绝（如参数/地址问题）：不盲目往下走
                return Err(FlashFailure::Failed(format!(
                    "设备未接受升级指令（{me}），本次未开始写入"
                )));
            }
            Err(me) => emit(FlashEvent::Log {
                message: format!("升级指令未确认（{me}），继续尝试连接设备…"),
            }),
        }
        if sleep_interruptible(Duration::from_millis(800), cancel) {
            return Err(FlashFailure::Cancelled(
                "已取消升级（尚未写入固件数据），可直接重新发起升级".into(),
            ));
        }
    } else {
        emit(FlashEvent::Log {
            message: "设备已处于等待升级状态".into(),
        });
    }

    emit(FlashEvent::Stage { stage: "ping".into() });
    let mut link = Link::open(&dev.port, bl_baud).map_err(|e| e.to_string())?;
    let info = flash::ping_cancellable(&mut link, cancel).map_err(|we| match we {
        WriteError::Cancelled(m) => FlashFailure::Cancelled(m),
        WriteError::Failed(m) => FlashFailure::Failed(format!(
            "{m}。请检查串口与 RS485 接线、确认设备供电正常；必要时断电后同时按住 KEY2 + KEY3 再上电重试"
        )),
    })?;

    // 协议与容量预检：在 BEGIN/擦写任何一页之前拦截不兼容设备
    if info.proto_ver != 3 {
        return Err(FlashFailure::Failed(
            "设备当前程序与升级包格式不兼容，请联系技术支持处理".into(),
        ));
    }
    let slot_bytes = (info.slot_pages as usize) * 512;
    if slot_bytes == 0 || enc.ciphertext.len() > slot_bytes {
        return Err(FlashFailure::Failed(
            "固件升级包大小超出设备可用容量，不适用于本设备".into(),
        ));
    }

    emit(FlashEvent::Log {
        message: "连接成功，准备写入固件升级包…".into(),
    });
    flash::write_image(&mut link, &enc.ciphertext, enc.crc32, cancel, &emit)?;
    let elapsed_ms = t0.elapsed().as_millis() as u64;
    Ok((
        format!("升级完成（写入耗时 {:.1} s）", elapsed_ms as f64 / 1000.0),
        elapsed_ms,
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sleep_interruptible_stops_early_on_cancel() {
        let cancel = AtomicBool::new(true);
        let t0 = Instant::now();
        assert!(sleep_interruptible(Duration::from_secs(5), &cancel));
        assert!(t0.elapsed() < Duration::from_millis(200));
    }
}
