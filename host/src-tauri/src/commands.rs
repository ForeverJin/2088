//! Tauri 命令层：串口枚举、PING、进入升级模式、复位、刷写。
//! 刷写在后台线程执行（串口 IO 是阻塞式的），进度/结果通过 Channel 推给前端。

use crate::crypto::{parse_key_hex, DEFAULT_UPDATE_KEY, DEFAULT_UPDATE_NONCE};
use crate::flash::{self, FlashEvent, PingInfo};
use crate::image;
use crate::link::Link;
use crate::modbus;
use crate::proto::{status_text, CMD_REBOOT, ST_OK};
use serde::{Deserialize, Serialize};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::Duration;
use tauri::ipc::Channel;
use tauri::State;

pub struct AppState {
    pub cancel: Arc<AtomicBool>,
    pub busy: Arc<AtomicBool>,
}

#[derive(Serialize)]
pub struct PingResult {
    pub proto_ver: u8,
    pub slot_pages: u16,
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

#[tauri::command]
pub async fn ping_bootloader(port: String, baud: u32) -> Result<PingResult, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut link = Link::open(&port, baud).map_err(|e| e.to_string())?;
        let info: PingInfo = flash::ping(&mut link)?;
        Ok(PingResult {
            proto_ver: info.proto_ver,
            slot_pages: info.slot_pages,
        })
    })
    .await
    .map_err(|e| format!("PING 失败：{e}"))?
}

/// 检测应用是否在线：Modbus 读版本寄存器 0x0000（应用默认 9600 / 从站 1）
#[tauri::command]
pub async fn check_connection(port: String, app_baud: Option<u32>, addr: Option<u8>) -> Result<u16, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let baud = app_baud.unwrap_or(9600);
        let addr = addr.unwrap_or(1);
        let regs = modbus::read_holding_registers(&port, baud, addr, 0x0000, 1)?;
        Ok(regs[0])
    })
    .await
    .map_err(|e| e.to_string())?
}

/// 写应用的动作寄存器 0x0022=0x5AA5，让应用复位进 Bootloader（应用默认 9600 / 从站 1）
#[tauri::command]
pub async fn enter_bootloader(port: String, app_baud: Option<u32>, addr: Option<u8>) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        let baud = app_baud.unwrap_or(9600);
        let addr = addr.unwrap_or(1);
        modbus::write_single_register(&port, baud, addr, modbus::REG_BOOT_CMD, modbus::ACTION_MAGIC)
    })
    .await
    .map_err(|e| e.to_string())?
}

/// REBOOT 命令：放弃升级并复位（旧镜像完整则正常启动旧应用）
#[tauri::command]
pub async fn reboot_device(port: String, baud: u32) -> Result<(), String> {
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
    /// 应用侧连接参数（升级时用它发进入指令，升级完用它确认应用回来）
    pub app_baud: Option<u32>,
    pub addr: Option<u8>,
    /// 64 位十六进制自定义密钥；缺省用内置密钥（须与 chacha20.c 一致）
    pub key_hex: Option<String>,
}

/// 启动刷写：立即返回，结果经 channel 推送（done / error 事件表示结束）。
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
    std::thread::spawn(move || {
        let result = run_flash(&args, &channel, &cancel);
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
    args: &FlashArgs,
    channel: &Channel<FlashEvent>,
    cancel: &AtomicBool,
) -> Result<(String, u64), String> {
    let t0 = std::time::Instant::now();
    let emit = |ev: FlashEvent| {
        let _ = channel.send(ev);
    };
    let bl_baud = args.bl_baud.unwrap_or(115200);
    let app_baud = args.app_baud.unwrap_or(9600);
    let addr = args.addr.unwrap_or(1);

    emit(FlashEvent::Log {
        message: format!("镜像 {}：读入 {} 字节", args.file_name, args.image.len()),
    });
    let data = image::load_image(&args.file_name, &args.image).map_err(|e| e.to_string())?;
    let key = match &args.key_hex {
        Some(k) => parse_key_hex(k)?,
        None => DEFAULT_UPDATE_KEY,
    };

    // 自动波特率流程：先按升级波特率试 PING（设备可能已在升级模式）；
    // 无应答则按应用波特率发进入指令，再切回升级波特率刷写
    emit(FlashEvent::Stage { stage: "ping".into() });
    let open_and_ping = |baud: u32| -> Result<(flash::PingInfo, Link), String> {
        let mut link = Link::open(&args.port, baud).map_err(|e| e.to_string())?;
        let info = flash::ping(&mut link)?;
        Ok((info, link))
    };
    let (info, mut link) = match open_and_ping(bl_baud) {
        Ok((info, link)) => {
            emit(FlashEvent::Log {
                message: "设备已在升级模式".into(),
            });
            (info, link)
        }
        Err(_) => {
            emit(FlashEvent::Log {
                message: format!(
                    "升级波特率无应答，按应用波特率 {} 发送进入指令…",
                    app_baud
                ),
            });
            match modbus::write_single_register(&args.port, app_baud, addr, modbus::REG_BOOT_CMD, modbus::ACTION_MAGIC) {
                Ok(()) => emit(FlashEvent::Log {
                    message: "已发送进入指令，等待设备复位…".into(),
                }),
                Err(me) => emit(FlashEvent::Log {
                    message: format!("进入指令未确认（{me}），继续尝试 PING"),
                }),
            }
            std::thread::sleep(Duration::from_millis(800));
            if cancelled_local(cancel) {
                return Err("已取消".into());
            }
            let (info, link) = open_and_ping(bl_baud).map_err(|e| {
                format!(
                    "{e}；提示：确认设备已进入升级模式（断电，同时按住 KEY2 + KEY3 再上电），串口/RS485 接线正确"
                )
            })?;
            (info, link)
        }
    };
    emit(FlashEvent::Log {
        message: format!(
            "Bootloader 已应答：协议 v{}，应用区 {} 页（{} 字节）",
            info.proto_ver,
            info.slot_pages,
            info.slot_pages as usize * 512
        ),
    });

    flash::write_image(&mut link, &data, &key, &DEFAULT_UPDATE_NONCE, cancel, &emit)?;
    drop(link);

    // 设备已复位回应用：等它启动，确认应用重新在线（非致命，失败只提示）
    emit(FlashEvent::Log {
        message: "设备已复位，等待应用启动…".into(),
    });
    std::thread::sleep(Duration::from_millis(1500));
    match modbus::read_holding_registers(&args.port, app_baud, addr, 0x0000, 1) {
        Ok(regs) => emit(FlashEvent::Log {
            message: format!(
                "应用已重新在线（版本 v{}.{}）",
                regs[0] >> 8,
                regs[0] & 0xFF
            ),
        }),
        Err(_) => emit(FlashEvent::Log {
            message: "暂未读到应用应答，可稍后点“检测设备”确认".into(),
        }),
    }

    let elapsed_ms = t0.elapsed().as_millis() as u64;
    Ok((
        format!("升级完成，设备复位后启动新固件（{:.1} s）", elapsed_ms as f64 / 1000.0),
        elapsed_ms,
    ))
}

fn cancelled_local(cancel: &AtomicBool) -> bool {
    cancel.load(std::sync::atomic::Ordering::Relaxed)
}
