//! 2088 上位机（Tauri 2）：固件升级（RS485 Bootloader 协议 v3）。
//! 协议细节见 Bootloader/README.md；Rust 实现与 tools/bl_flash.py 一一对应。

pub mod commands;
pub mod crypto;
pub mod flash;
pub mod image;
pub mod link;
pub mod modbus;
pub mod proto;

use commands::AppState;
use std::sync::atomic::AtomicBool;
use std::sync::{Arc, Mutex};

pub fn run() {
    tauri::Builder::default()
        .manage(AppState {
            cancel: Arc::new(AtomicBool::new(false)),
            busy: Arc::new(AtomicBool::new(false)),
            device: Arc::new(Mutex::new(None)),
        })
        .invoke_handler(tauri::generate_handler![
            commands::list_ports,
            commands::connect_device,
            commands::disconnect_device,
            commands::device_status,
            commands::enter_bootloader,
            commands::reset_device,
            commands::reboot_bootloader,
            commands::flash_firmware,
            commands::cancel_flash,
        ])
        .run(tauri::generate_context!())
        .expect("error while running tauri application");
}
