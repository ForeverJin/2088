// Prevents additional console window on Windows in release, DO NOT REMOVE!!
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use std::io::Write;

/// release 是 windows 子系统无控制台，stderr 重定向常常拿不到内容；
/// 用 panic hook 主动把崩溃位置/信息写进本地文件，便于现场排障（不依赖控制台）。
fn install_panic_hook() {
    std::panic::set_hook(Box::new(|info| {
        let line = format!(
            "=== panic at {:?} ===\n{info}\nbacktrace:\n{}\n\n",
            std::time::SystemTime::now(),
            std::backtrace::Backtrace::force_capture()
        );
        let path = std::env::current_exe()
            .ok()
            .and_then(|p| p.parent().map(|d| d.join("crash.log")))
            .unwrap_or_else(|| std::env::temp_dir().join("2088_host_crash.log"));
        let written = std::fs::OpenOptions::new()
            .create(true)
            .append(true)
            .open(&path)
            .and_then(|mut f| f.write_all(line.as_bytes()))
            .is_ok();
        if !written {
            // exe 目录不可写（如安装到受保护目录）时退回临时目录
            let fallback = std::env::temp_dir().join("2088_host_crash.log");
            if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(fallback) {
                let _ = f.write_all(line.as_bytes());
            }
        }
    }));
}

fn main() {
    install_panic_hook();
    host_lib::run();
}
