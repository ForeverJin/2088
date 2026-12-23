//! Tauri 命令层：设备连接状态机 + 刷写。
//! 用户视角只有"设备"一个概念：连接（自动识别设备当前状态）、保活、升级。
//! 应用固件/Bootloader、波特率切换都是内部细节，不进 UI 文案。

use crate::crypto::{parse_key_hex, DEFAULT_UPDATE_KEY, DEFAULT_UPDATE_NONCE};
use crate::flash::{self, FlashEvent};
use crate::image;
use crate::link::Link;
use crate::modbus;
use crate::proto::{status_text, CMD_REBOOT, ST_OK};
use serde::{Deserialize, Serialize};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tauri::ipc::Channel;
use tauri::State;

pub struct AppState {
    pub cancel: Arc<AtomicBool>,
    pub busy: Arc<AtomicBool>,
    /// 已连接的设备；升级执行期间保持原值但 busy=true（状态查询直接报升级中）
    pub device: Arc<Mutex<Option<StoredDevice>>>,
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
    pub port: String,
    pub app_baud: u32,
    pub bl_baud: u32,
    pub addr: u8,
    pub kind: DeviceKind,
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

/// 探测设备：先按应用波特率读版本寄存器（正常状态），
/// 无应答再按升级波特率发 PING（设备停在升级模式，如刚出厂/刷坏/按键进入）。
fn probe_device(port: &str, app_baud: u32, bl_baud: u32, addr: u8) -> Result<StoredDevice, String> {
    if let Ok(regs) = modbus::read_holding_registers(port, app_baud, addr, 0x0000, 1) {
        return Ok(StoredDevice {
            port: port.into(),
            app_baud,
            bl_baud,
            addr,
            kind: DeviceKind::App { version: regs[0] },
        });
    }
    if let Ok(mut link) = Link::open(port, bl_baud) {
        if let Ok(info) = flash::ping_probe(&mut link) {
            return Ok(StoredDevice {
                port: port.into(),
                app_baud,
                bl_baud,
                addr,
                kind: DeviceKind::Upgrade {
                    proto_ver: info.proto_ver,
                    slot_pages: info.slot_pages,
                },
            });
        }
    }
    Err("设备无应答：检查串口、波特率、RS485 接线（A/B）和设备供电".into())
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
        return Err("升级进行中，无法连接".into());
    }
    let app_baud = app_baud.unwrap_or(9600);
    let bl_baud = bl_baud.unwrap_or(115200);
    let addr = addr.unwrap_or(1);
    let device = state.device.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let dev = probe_device(&port, app_baud, bl_baud, addr)?;
        let view = dev.view();
        *device.lock().unwrap() = Some(dev);
        Ok(view)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn disconnect_device(state: State<'_, AppState>) -> Result<(), String> {
    *state.device.lock().unwrap() = None;
    Ok(())
}

/// 查询设备状态并保活：按已连接模式发对应查询，失联自动断开。
/// 前端定时轮询；升级期间只报 busy，不做串口操作。
#[tauri::command]
pub async fn device_status(state: State<'_, AppState>) -> Result<DeviceView, String> {
    let busy = state.busy.clone();
    let device = state.device.clone();
    tauri::async_runtime::spawn_blocking(move || {
        if busy.load(Ordering::SeqCst) {
            return Ok(DeviceView::disconnected(true));
        }
        let mut guard = device.lock().unwrap();
        let Some(mut dev) = guard.clone() else {
            return Ok(DeviceView::disconnected(false));
        };
        let alive = match &dev.kind {
            DeviceKind::App { .. } => {
                match modbus::read_holding_registers(&dev.port, dev.app_baud, dev.addr, 0x0000, 1) {
                    Ok(regs) => {
                        dev.kind = DeviceKind::App { version: regs[0] };
                        true
                    }
                    Err(_) => false,
                }
            }
            DeviceKind::Upgrade { .. } => Link::open(&dev.port, dev.bl_baud)
                .map(|mut l| flash::ping_probe(&mut l).is_ok())
                .unwrap_or(false),
        };
        if alive {
            Ok(dev.view())
        } else {
            *guard = None;
            Ok(DeviceView::disconnected(false))
        }
    })
    .await
    .map_err(|e| e.to_string())?
}

/// 手动让应用复位进升级模式（高级调试用）
#[tauri::command]
pub async fn enter_bootloader(
    port: String,
    app_baud: Option<u32>,
    addr: Option<u8>,
) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        let baud = app_baud.unwrap_or(9600);
        let addr = addr.unwrap_or(1);
        modbus::write_single_register(&port, baud, addr, modbus::REG_BOOT_CMD, modbus::ACTION_MAGIC)
    })
    .await
    .map_err(|e| e.to_string())?
}

/// 软复位设备（动作寄存器 0x0023=0x5AA5，固件需含此寄存器）：应答后复位回正常固件
#[tauri::command]
pub async fn reset_device(
    port: String,
    app_baud: Option<u32>,
    addr: Option<u8>,
) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        let baud = app_baud.unwrap_or(9600);
        let addr = addr.unwrap_or(1);
        modbus::write_single_register(&port, baud, addr, modbus::REG_RESET_CMD, modbus::ACTION_MAGIC)
    })
    .await
    .map_err(|e| e.to_string())?
}

/// 复位 Bootloader（REBOOT 命令，放弃升级；仅升级模式下有应答；高级调试用）
#[tauri::command]
pub async fn reboot_bootloader(port: String, baud: u32) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut link = Link::open(&port, baud).map_err(|e| e.to_string())?;
        let (st, _) = link
            .request_retry(CMD_REBOOT, 0, &[], Duration::from_millis(1000), 3, None)
            .map_err(|e| e.to_string())?;
        if st != ST_OK {
            return Err(format!("REBOOT 失败：{}", status_text(st)));
        }
        Ok(())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FlashArgs {
    pub port: String,
    /// Bootloader 升级波特率（BL_UART_BAUD，默认 115200）
    pub bl_baud: Option<u32>,
    pub file_name: String,
    /// 固件文件原始字节（前端 <input type=file> 读入；.hex 为 ASCII 文本）
    pub image: Vec<u8>,
    pub app_baud: Option<u32>,
    pub addr: Option<u8>,
    /// 64 位十六进制自定义密钥；缺省用内置密钥（须与 chacha20.c 一致）
    pub key_hex: Option<String>,
}

/// 启动刷写：要求已连接设备；立即返回，结果经 channel 推送。
/// 升级结束后自动重新探测设备并恢复连接。
#[tauri::command]
pub async fn flash_firmware(
    args: FlashArgs,
    channel: Channel<FlashEvent>,
    state: State<'_, AppState>,
) -> Result<(), String> {
    if state.busy.swap(true, Ordering::SeqCst) {
        return Err("已有升级任务在进行".into());
    }
    let dev = state.device.lock().unwrap().clone();
    let Some(dev) = dev else {
        state.busy.store(false, Ordering::SeqCst);
        return Err("请先连接设备".into());
    };
    state.cancel.store(false, Ordering::SeqCst);

    let cancel = state.cancel.clone();
    let busy = state.busy.clone();
    let device = state.device.clone();
    std::thread::spawn(move || {
        let result = run_flash(&dev, &args, &channel, &cancel);
        // 设备复位后等应用启动，再重新探测并恢复连接（无论刷写成败）
        std::thread::sleep(Duration::from_millis(1500));
        let reconnected = probe_device(&dev.port, dev.app_baud, dev.bl_baud, dev.addr).ok();
        match &reconnected {
            Some(d) => {
                let msg = match &d.kind {
                    DeviceKind::App { version } => {
                        format!("已重新连接（固件 v{}.{}）", version >> 8, version & 0xFF)
                    }
                    DeviceKind::Upgrade { .. } => "已重新连接（设备等待升级）".into(),
                };
                let _ = channel.send(FlashEvent::Log { message: msg });
            }
            None => {
                let _ = channel.send(FlashEvent::Log {
                    message: "未能自动恢复连接，请手动重新连接".into(),
                });
            }
        }
        *device.lock().unwrap() = reconnected;
        busy.store(false, Ordering::SeqCst);
        match result {
            Ok((message, elapsed_ms)) => {
                let _ = channel.send(FlashEvent::Done { message, elapsed_ms });
            }
            Err(message) => {
                let _ = channel.send(FlashEvent::Error { message });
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

fn run_flash(
    dev: &StoredDevice,
    args: &FlashArgs,
    channel: &Channel<FlashEvent>,
    cancel: &AtomicBool,
) -> Result<(String, u64), String> {
    let t0 = Instant::now();
    let emit = |ev: FlashEvent| {
        let _ = channel.send(ev);
    };
    let bl_baud = args.bl_baud.unwrap_or(dev.bl_baud);

    emit(FlashEvent::Log {
        message: format!("镜像 {}：读入 {} 字节", args.file_name, args.image.len()),
    });
    // .enc = 协议 v3 预加密分发文件（密文直传，工具不含密钥，END CRC32 用文件头里的明文 CRC）；
    // .hex/.bin = 明文镜像，发送时用密钥逐块加密
    let (data, key, end_crc) = if args.file_name.to_ascii_lowercase().ends_with(".enc") {
        let enc = image::load_enc(&args.image).map_err(|e| e.to_string())?;
        emit(FlashEvent::Log {
            message: format!(
                "预加密镜像 {}：{} 字节（直传密文，明文 CRC32=0x{:08X}）",
                args.file_name, enc.total_len, enc.crc32
            ),
        });
        (enc.ciphertext, None, Some(enc.crc32))
    } else {
        let key = match &args.key_hex {
            Some(k) => parse_key_hex(k)?,
            None => DEFAULT_UPDATE_KEY,
        };
        (
            image::load_image(&args.file_name, &args.image).map_err(|e| e.to_string())?,
            Some(key),
            None,
        )
    };

    // 若设备在正常运行固件：用当前波特率直接发升级指令，让它复位进升级模式
    if let DeviceKind::App { version } = dev.kind {
        emit(FlashEvent::Log {
            message: format!(
                "发送升级指令（当前固件 v{}.{}）…",
                version >> 8,
                version & 0xFF
            ),
        });
        match modbus::write_single_register(&dev.port, dev.app_baud, dev.addr, modbus::REG_BOOT_CMD, modbus::ACTION_MAGIC) {
            Ok(()) => emit(FlashEvent::Log {
                message: "应用已应答，设备复位中…".into(),
            }),
            Err(me) => emit(FlashEvent::Log {
                message: format!("升级指令未确认（{me}），继续尝试…"),
            }),
        }
        std::thread::sleep(Duration::from_millis(800));
        if cancel.load(Ordering::Relaxed) {
            return Err("已取消".into());
        }
    } else {
        emit(FlashEvent::Log {
            message: "设备已处于升级模式".into(),
        });
    }

    emit(FlashEvent::Stage { stage: "ping".into() });
    let mut link = Link::open(&dev.port, bl_baud).map_err(|e| e.to_string())?;
    let info = flash::ping(&mut link).map_err(|e| {
        format!(
            "{e}；提示：确认设备已进入升级模式（断电，同时按住 KEY2 + KEY3 再上电），串口/RS485 接线正确"
        )
    })?;
    emit(FlashEvent::Log {
        message: format!(
            "握手成功：协议 v{}，应用区 {} 页（{} 字节）",
            info.proto_ver,
            info.slot_pages,
            info.slot_pages as usize * 512
        ),
    });

    flash::write_image(
        &mut link,
        &data,
        key.as_ref(),
        Some(&DEFAULT_UPDATE_NONCE),
        end_crc,
        cancel,
        &emit,
    )?;
    let elapsed_ms = t0.elapsed().as_millis() as u64;
    Ok((
        format!("升级完成，设备复位后启动新固件（{:.1} s）", elapsed_ms as f64 / 1000.0),
        elapsed_ms,
    ))
}
