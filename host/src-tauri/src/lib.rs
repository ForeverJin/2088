//! 2088 上位机（Tauri 2）：RS485 固件升级（升级包直传，协议见 Bootloader/README.md）。

pub mod commands;
pub mod flash;
pub mod image;
pub mod link;
pub mod modbus;
pub mod proto;

use commands::AppState;
use std::sync::atomic::{AtomicBool, AtomicU64};
use std::sync::{Arc, Mutex};

pub fn run() {
    tauri::Builder::default()
        .manage(AppState {
            cancel: Arc::new(AtomicBool::new(false)),
            busy: Arc::new(AtomicBool::new(false)),
            port_lock: Arc::new(Mutex::new(())),
            device: Arc::new(Mutex::new(None)),
            next_conn_id: Arc::new(AtomicU64::new(1)),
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
