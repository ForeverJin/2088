//! 最小 Modbus RTU 主站：FC06 写单寄存器。
//! 用于让运行中的应用复位进入 Bootloader：写动作寄存器 0x0022 = 0x5AA5
//! （app_modbus.c 的 MB_SRC_ACT_BOOTLOADER）；应用先应答，约 20 ms 后软复位。
//! 应答失败视为"设备可能已在 Bootloader"，由调用方决定是否继续。

use crate::proto::crc16;
use serialport::{ClearBuffer, DataBits, Parity, SerialPort, StopBits};
use std::io::{ErrorKind, Read, Write};
use std::time::{Duration, Instant};

pub const REG_BOOT_CMD: u16 = 0x0022;
/// 软复位（固件 ≥ 0x0023 版本支持）：应用应答后复位，走正常启动流程回应用
pub const REG_RESET_CMD: u16 = 0x0023;
pub const ACTION_MAGIC: u16 = 0x5A_A5;

/// 与 tools/modbus_test.py 的 Modbus(timeout=0.3) 一致
const RESP_TIMEOUT: Duration = Duration::from_millis(300);
const PORT_POLL: Duration = Duration::from_millis(20);

fn open_port(port_name: &str, baud: u32) -> Result<Box<dyn SerialPort>, String> {
    let port = serialport::new(port_name, baud)
        .data_bits(DataBits::Eight)
        .parity(Parity::None)
        .stop_bits(StopBits::One)
        .timeout(PORT_POLL)
        .open()
        .map_err(|e| format!("打开串口 {port_name} 失败：{e}"))?;
    std::thread::sleep(Duration::from_millis(50));
    let _ = port.clear(ClearBuffer::Input);
    Ok(port)
}

fn with_crc(frame: &mut Vec<u8>) {
    let crc = crc16(frame);
    frame.push(crc as u8);
    frame.push((crc >> 8) as u8);
}

/// 读应答直到 expect 字节或超时；超时返回 Err
fn read_response(port: &mut Box<dyn SerialPort>, expect: usize) -> Result<Vec<u8>, String> {
    let deadline = Instant::now() + RESP_TIMEOUT;
    let mut resp = Vec::with_capacity(expect);
    while resp.len() < expect {
        if Instant::now() >= deadline {
            return Err("设备无应答".into());
        }
        let mut chunk = [0u8; 64];
        match port.read(&mut chunk) {
            Ok(n) if n > 0 => resp.extend_from_slice(&chunk[..n.min(expect - resp.len())]),
            Ok(_) => {}
            Err(ref e) if e.kind() == ErrorKind::TimedOut || e.kind() == ErrorKind::WouldBlock => {}
            Err(e) => return Err(format!("串口读取失败：{e}")),
        }
    }
    Ok(resp)
}

/// 校验 RTU 帧 CRC（最后两字节，LE）
fn check_crc(frame: &[u8]) -> Result<(), String> {
    if frame.len() < 4 {
        return Err("应答帧过短".into());
    }
    let n = frame.len();
    let stored = u16::from_le_bytes([frame[n - 2], frame[n - 1]]);
    if crc16(&frame[..n - 2]) != stored {
        return Err("应答帧 CRC 错误".into());
    }
    Ok(())
}

/// FC06 写单寄存器并等 8 字节回显应答
pub fn write_single_register(
    port_name: &str,
    baud: u32,
    addr: u8,
    reg: u16,
    value: u16,
) -> Result<(), String> {
    let mut port = open_port(port_name, baud)?;
    let mut frame = vec![addr, 0x06];
    frame.extend_from_slice(&reg.to_be_bytes());
    frame.extend_from_slice(&value.to_be_bytes());
    with_crc(&mut frame);

    port.write_all(&frame)
        .map_err(|e| format!("串口写入失败：{e}"))?;
    port.flush().map_err(|e| format!("串口写入失败：{e}"))?;

    // 正常应答 = 8 字节回显；设备随后约 20 ms 软复位进升级模式
    let resp = read_response(&mut port, 8).map_err(|_| {
        "未收到应答：设备可能已在 Bootloader，可直接继续升级".to_string()
    })?;
    if resp[0] != addr || resp[1] != 0x06 {
        return Err("进入指令应答帧不匹配".into());
    }
    check_crc(&resp)
}

/// FC03 读保持寄存器，返回 cnt 个 u16（大端解析，与 tools/modbus_test.py 一致）
pub fn read_holding_registers(
    port_name: &str,
    baud: u32,
    addr: u8,
    reg: u16,
    cnt: u16,
) -> Result<Vec<u16>, String> {
    let mut port = open_port(port_name, baud)?;
    let mut frame = vec![addr, 0x03];
    frame.extend_from_slice(&reg.to_be_bytes());
    frame.extend_from_slice(&cnt.to_be_bytes());
    with_crc(&mut frame);

    port.write_all(&frame)
        .map_err(|e| format!("串口写入失败：{e}"))?;
    port.flush().map_err(|e| format!("串口写入失败：{e}"))?;

    // 应答 = addr 03 n data(2n) crcLo crcHi
    let expect = 5 + cnt as usize * 2;
    let resp = read_response(&mut port, expect)?;
    if resp[0] != addr || resp[1] != 0x03 || resp[2] as usize != cnt as usize * 2 {
        return Err("读寄存器应答帧不匹配".into());
    }
    check_crc(&resp)?;
    Ok(resp[3..3 + cnt as usize * 2]
        .chunks_exact(2)
        .map(|b| u16::from_be_bytes([b[0], b[1]]))
        .collect())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// FC06 帧与 tools/modbus_test.py 的 crc16 同口径：
    /// `01 06 00 22 5A A5` → CRC16 = 0x1BD3，低字节在前 → `D3 1B`
    #[test]
    fn crc_matches_modbus_tool() {
        let body = [0x01u8, 0x06, 0x00, 0x22, 0x5A, 0xA5];
        let crc = crc16(&body);
        assert_eq!(crc, 0x1BD3);
        let mut frame = body.to_vec();
        frame.push(crc as u8);
        frame.push((crc >> 8) as u8);
        assert_eq!(frame[6], 0xD3);
        assert_eq!(frame[7], 0x1B);
    }

    /// FC03 读版本寄存器 `01 03 00 00 00 01` → CRC16 = 0x0A84（线上字节 `84 0A`，小端）
    #[test]
    fn crc_fc03_read_version() {
        let body = [0x01u8, 0x03, 0x00, 0x00, 0x00, 0x01];
        assert_eq!(crc16(&body), 0x0A84);
    }

    /// check_crc：合法帧通过，坏 CRC 报错
    #[test]
    fn crc_check() {
        let mut frame = vec![0x01u8, 0x06, 0x00, 0x22, 0x5A, 0xA5];
        with_crc(&mut frame);
        assert_eq!(frame.len(), 8);
        assert!(check_crc(&frame).is_ok());
        frame[6] ^= 0xFF;
        assert!(check_crc(&frame).is_err());
    }
}
