//! 真机验证工具：直接调用与界面相同的 Rust 协议实现（不经 Tauri 前端）。
//!
//! 用法（在 host/src-tauri 下）：
//!   cargo run --example bltool -- ports
//!   cargo run --example bltool -- COM6 ping
//!   cargo run --example bltool -- COM6 flash D:\UGit\2088\release\<目录>\2088_app.enc
//!
//! 只认 .enc 升级包（与界面一致，工具不含密钥）；
//! 供开发期硬件联调用；日常刷写请用界面或 tools/bl_flash.py。

use std::sync::atomic::AtomicBool;
use std::time::Instant;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() >= 2 && args[1] == "ports" {
        for p in serialport::available_ports().expect("枚举失败") {
            println!("{} | {:?}", p.port_name, p.port_type);
        }
        return;
    }
    if args.len() < 3 {
        eprintln!("用法: bltool ports | bltool <port> ping | bltool <port> flash <固件包.enc>");
        std::process::exit(2);
    }
    let port = &args[1];
    let action = args[2].as_str();

    let mut link = match host_lib::link::Link::open(port, 115200) {
        Ok(l) => l,
        Err(e) => {
            eprintln!("失败：{e}");
            std::process::exit(1);
        }
    };

    match action {
        "ping" => match host_lib::flash::ping(&mut link) {
            Ok(info) => println!(
                "Bootloader 已应答：协议 v{}，应用区 {} 页（{} 字节）",
                info.proto_ver,
                info.slot_pages,
                info.slot_pages as usize * 512
            ),
            Err(e) => {
                eprintln!("失败：{e}");
                std::process::exit(1);
            }
        },
        "flash" => {
            let path = args.get(3).expect("flash 需要 .enc 路径");
            let raw = std::fs::read(path).expect("读取升级包失败");
            let img = host_lib::image::load_enc(&raw).expect("解析 .enc 升级包失败");
            println!(
                "升级包 {path}：{} 字节，提交 CRC32=0x{:08X}",
                img.ciphertext.len(),
                img.crc32
            );
            match host_lib::flash::ping(&mut link) {
                Ok(info) if info.proto_ver == 3 => {}
                Ok(info) => {
                    eprintln!("协议版本 v{} 与 .enc（协议 v3）不兼容", info.proto_ver);
                    std::process::exit(1);
                }
                Err(e) => {
                    eprintln!("PING 失败：{e}");
                    std::process::exit(1);
                }
            }
            let cancel = AtomicBool::new(false);
            let t0 = Instant::now();
            let emit = |ev: host_lib::flash::FlashEvent| match ev {
                host_lib::flash::FlashEvent::Progress { block, total, elapsed_ms } => {
                    if block % 32 == 0 || block == total {
                        println!("  块 {block}/{total} ({:.1} s)", elapsed_ms as f64 / 1000.0);
                    }
                }
                host_lib::flash::FlashEvent::Log { message } => println!("  {message}"),
                _ => {}
            };
            match host_lib::flash::write_image(&mut link, &img.ciphertext, img.crc32, &cancel, &emit) {
                Ok(()) => println!(
                    "升级完成，设备复位后启动新固件（{:.1} s）",
                    t0.elapsed().as_secs_f64()
                ),
                Err(e) => {
                    eprintln!("失败：{e}");
                    std::process::exit(1);
                }
            }
        }
        _ => {
            eprintln!("未知动作：{action}");
            std::process::exit(2);
        }
    }
}
