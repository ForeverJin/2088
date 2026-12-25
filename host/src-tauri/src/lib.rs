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

/// 清掉以前升级留下的临时目录。updater 插件把下载的安装包解压到
/// `<临时目录>/<程序名>-<版本>-updater-<随机>`，装完并不清理，所以每次启动后顺手删掉。
/// `name` 就是插件用的程序名（`package_info().name`）。
fn clean_updater_temp_dirs(name: String) {
    let prefix = format!("{name}-");
    std::thread::spawn(move || {
        // 升级后新程序是被安装器拉起来的，安装器自己还要一点时间才退出；它没退出时目录删不掉
        std::thread::sleep(std::time::Duration::from_secs(5));
        let Ok(entries) = std::fs::read_dir(std::env::temp_dir()) else {
            return;
        };
        for entry in entries.flatten() {
            let is_ours = entry
                .file_name()
                .to_str()
                .is_some_and(|n| n.starts_with(&prefix) && n.contains("-updater-"));
            if is_ours && entry.path().is_dir() {
                let _ = std::fs::remove_dir_all(entry.path());
            }
        }
    });
}

pub fn run() {
    tauri::Builder::default()
        // 自升级：从 tauri.conf.json 的 plugins.updater.endpoints 读版本信息，校验签名后安装
        .plugin(tauri_plugin_updater::Builder::new().build())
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
        .setup(|app| {
            clean_updater_temp_dirs(app.package_info().name.clone());
            Ok(())
        })
        .run(tauri::generate_context!())
        .expect("error while running tauri application");
}
