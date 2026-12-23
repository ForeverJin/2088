//! 最小 Modbus RTU 主站：FC03 读保持寄存器、FC06 写单寄存器。
//! 用于读取设备版本、让运行中的应用复位进入升级（0x0022）或软复位（0x0023）。
//! 完整支持 Modbus 异常应答（5 字节）解析；站地址严格限制在 1..=247，拒绝广播地址 0
//! 与保留地址 248..255，避免误把总线上所有设备一起复位进升级模式。

use crate::proto::crc16;
use serialport::{ClearBuffer, DataBits, Parity, SerialPort, StopBits};
use std::io::{ErrorKind, Write};
use std::time::{Duration, Instant};

pub const REG_BOOT_CMD: u16 = 0x0022;
/// 软复位（固件 0x0023 动作寄存器支持）：应用应答后复位，走正常启动流程回应用
pub const REG_RESET_CMD: u16 = 0x0023;
pub const ACTION_MAGIC: u16 = 0x5A_A5;

const RESP_TIMEOUT: Duration = Duration::from_millis(300);
const PORT_POLL: Duration = Duration::from_millis(20);

#[derive(Debug)]
pub enum ModbusError {
    InvalidAddress(u8),
    Open(String),
    Io(String),
    NoResponse,
    Exception(u8),
    BadFrame(String),
}

impl ModbusError {
    /// 设备明确回了 Modbus 异常帧（区别于超时无应答或串口打不开）
    pub fn is_exception(&self) -> bool {
        matches!(self, ModbusError::Exception(_))
    }

    /// 非法功能码 / 非法寄存器地址：一般是固件版本不支持该操作
    pub fn is_unsupported(&self) -> bool {
        matches!(self, ModbusError::Exception(1 | 2))
    }
}

impl std::fmt::Display for ModbusError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ModbusError::InvalidAddress(a) => write!(f, "设备地址 {a} 无效（允许范围 1~247）"),
            ModbusError::Open(m) | ModbusError::Io(m) => write!(f, "{m}"),
            ModbusError::NoResponse => write!(f, "设备无应答（超时）"),
            ModbusError::Exception(code) => {
                let desc = match code {
                    1 => "不支持该功能码",
                    2 => "寄存器地址不支持",
                    3 => "参数值非法",
                    4 => "设备执行失败",
                    _ => "未知异常",
                };
                write!(f, "设备返回异常：{desc}（代码 {code}）")
            }
            ModbusError::BadFrame(detail) => write!(f, "应答帧异常（{detail}）"),
        }
    }
}

impl std::error::Error for ModbusError {}

/// 只允许单播从站地址 1..=247（0 是广播，写动作会在多机总线上同时触发所有设备）
pub fn validate_slave_addr(addr: u8) -> Result<(), ModbusError> {
    if (1..=247).contains(&addr) {
        Ok(())
    } else {
        Err(ModbusError::InvalidAddress(addr))
    }
}

fn open_port(port_name: &str, baud: u32) -> Result<Box<dyn SerialPort>, ModbusError> {
    let port = serialport::new(port_name, baud)
        .data_bits(DataBits::Eight)
        .parity(Parity::None)
        .stop_bits(StopBits::One)
        .timeout(PORT_POLL)
        .open()
        .map_err(|e| ModbusError::Open(format!("打开串口 {port_name} 失败：{e}")))?;
    // 留出 Modbus 3.5 字符帧间隔并清掉打开瞬间的残留字节
    std::thread::sleep(Duration::from_millis(50));
    let _ = port.clear(ClearBuffer::Input);
    Ok(port)
}

fn with_crc(frame: &mut Vec<u8>) {
    let crc = crc16(frame);
    frame.push(crc as u8);
    frame.push((crc >> 8) as u8);
}

fn check_crc(frame: &[u8]) -> Result<(), ModbusError> {
    if frame.len() < 4 {
        return Err(ModbusError::BadFrame("帧长度不足".into()));
    }
    let n = frame.len();
    let stored = u16::from_le_bytes([frame[n - 2], frame[n - 1]]);
    if crc16(&frame[..n - 2]) != stored {
        return Err(ModbusError::BadFrame("CRC 校验失败".into()));
    }
    Ok(())
}

/// 在 deadline 前读满 buf（串口短超时轮询，超时返回 NoResponse）
fn read_exact_until(
    port: &mut dyn SerialPort,
    buf: &mut [u8],
    deadline: Instant,
) -> Result<(), ModbusError> {
    let mut pos = 0;
    while pos < buf.len() {
        if Instant::now() >= deadline {
            return Err(ModbusError::NoResponse);
        }
        match port.read(&mut buf[pos..]) {
            Ok(n) if n > 0 => pos += n,
            Ok(_) => {}
            Err(ref e)
                if e.kind() == ErrorKind::TimedOut
                    || e.kind() == ErrorKind::WouldBlock
                    || e.kind() == ErrorKind::Interrupted => {}
            Err(e) => return Err(ModbusError::Io(format!("串口读取失败：{e}"))),
        }
    }
    Ok(())
}

/// 从串口流中收一帧：先对齐站地址（跳过杂散字节），异常帧收 5 字节、正常帧收 normal_len 字节
fn read_frame(
    port: &mut dyn SerialPort,
    addr: u8,
    normal_len: usize,
) -> Result<Vec<u8>, ModbusError> {
    let deadline = Instant::now() + RESP_TIMEOUT;
    loop {
        if Instant::now() >= deadline {
            return Err(ModbusError::NoResponse);
        }
        let mut first = [0u8; 1];
        read_exact_until(port, &mut first, deadline)?;
        if first[0] == addr {
            break;
        }
    }

    let mut head = [0u8; 2];
    head[0] = addr;
    read_exact_until(port, &mut head[1..], deadline)?;
    let func = head[1];

    let total = if func & 0x80 != 0 {
        5 // Modbus 异常应答固定 5 字节
    } else {
        normal_len
    };
    let mut frame = vec![addr, func];
    let mut rest = vec![0u8; total - 2];
    read_exact_until(port, &mut rest, deadline)?;
    frame.extend_from_slice(&rest);
    Ok(frame)
}

/// 纯函数解析完整应答帧：统一处理异常帧、CRC、长度、地址/回显一致性（便于脱离串口单测）
fn parse_response_frame(
    frame: &[u8],
    addr: u8,
    fc: u8,
    cnt: u16,
    write_req: Option<&[u8]>,
) -> Result<Vec<u16>, ModbusError> {
    if frame.len() >= 2 && frame[1] & 0x80 != 0 {
        if frame.len() != 5 {
            return Err(ModbusError::BadFrame("异常帧长度错误".into()));
        }
        check_crc(frame)?;
        if frame[0] != addr || frame[1] != (fc | 0x80) {
            return Err(ModbusError::BadFrame("异常帧地址或功能码不符".into()));
        }
        return Err(ModbusError::Exception(frame[2]));
    }

    if fc == 0x03 {
        let expect = 5 + cnt as usize * 2;
        if frame.len() != expect || frame[2] as usize != cnt as usize * 2 {
            return Err(ModbusError::BadFrame("读寄存器应答长度不符".into()));
        }
        if frame[0] != addr || frame[1] != fc {
            return Err(ModbusError::BadFrame("读寄存器应答地址/功能码不符".into()));
        }
        check_crc(frame)?;
        Ok(frame[3..3 + cnt as usize * 2]
            .as_chunks::<2>()
            .0
            .iter()
            .map(|b| u16::from_be_bytes(*b))
            .collect())
    } else if fc == 0x06 {
        if frame.len() != 8 {
            return Err(ModbusError::BadFrame("写寄存器应答长度不符".into()));
        }
        check_crc(frame)?;
        let req = write_req.ok_or_else(|| ModbusError::BadFrame("缺少请求回显基准".into()))?;
        if frame[0] != addr || frame[1] != fc || frame[2..6] != req[2..6] {
            return Err(ModbusError::BadFrame("写寄存器回显不一致".into()));
        }
        Ok(Vec::new())
    } else {
        Err(ModbusError::BadFrame(format!("不支持的功能码 0x{fc:02X}")))
    }
}

/// FC06 写单寄存器并等 8 字节回显应答；收到异常帧时返回 ModbusError::Exception(code)
pub fn write_single_register(
    port_name: &str,
    baud: u32,
    addr: u8,
    reg: u16,
    value: u16,
) -> Result<(), ModbusError> {
    validate_slave_addr(addr)?;
    let mut port = open_port(port_name, baud)?;
    let mut req = vec![addr, 0x06];
    req.extend_from_slice(&reg.to_be_bytes());
    req.extend_from_slice(&value.to_be_bytes());
    with_crc(&mut req);

    port.write_all(&req)
        .and_then(|()| port.flush())
        .map_err(|e| ModbusError::Io(format!("串口写入失败：{e}")))?;

    let resp = read_frame(port.as_mut(), addr, 8)?;
    parse_response_frame(&resp, addr, 0x06, 0, Some(&req))?;
    Ok(())
}

/// FC03 读保持寄存器，返回 cnt 个 u16（大端解析）
pub fn read_holding_registers(
    port_name: &str,
    baud: u32,
    addr: u8,
    reg: u16,
    cnt: u16,
) -> Result<Vec<u16>, ModbusError> {
    validate_slave_addr(addr)?;
    if cnt == 0 || cnt > 125 {
        return Err(ModbusError::BadFrame("读取寄存器数量无效".into()));
    }
    let mut port = open_port(port_name, baud)?;
    let mut req = vec![addr, 0x03];
    req.extend_from_slice(&reg.to_be_bytes());
    req.extend_from_slice(&cnt.to_be_bytes());
    with_crc(&mut req);

    port.write_all(&req)
        .and_then(|()| port.flush())
        .map_err(|e| ModbusError::Io(format!("串口写入失败：{e}")))?;

    let resp = read_frame(port.as_mut(), addr, 5 + cnt as usize * 2)?;
    parse_response_frame(&resp, addr, 0x03, cnt, None)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// FC06 帧与 tools/modbus_test.py 的 crc16 同口径：
    /// `01 06 00 22 5A A5` → CRC16 = 0x1BD3，低字节在前 → `D3 1B`
    #[test]
    fn crc_matches_modbus_tool() {
        let body = [0x01u8, 0x06, 0x00, 0x22, 0x5A, 0xA5];
        assert_eq!(crc16(&body), 0x1BD3);
    }

    #[test]
    fn fc03_read_version_crc() {
        assert_eq!(crc16(&[0x01, 0x03, 0x00, 0x00, 0x00, 0x01]), 0x0A84);
    }

    #[test]
    fn rejects_broadcast_and_reserved_addresses() {
        assert!(validate_slave_addr(0).is_err());
        assert!(validate_slave_addr(248).is_err());
        assert!(validate_slave_addr(255).is_err());
        assert!(validate_slave_addr(1).is_ok());
        assert!(validate_slave_addr(247).is_ok());
    }

    #[test]
    fn parses_fc06_echo_and_rejects_tampered_echo() {
        let mut req = vec![1u8, 0x06, 0x00, 0x22, 0x5A, 0xA5];
        with_crc(&mut req);
        let mut resp = req.clone();
        assert!(parse_response_frame(&resp, 1, 0x06, 0, Some(&req)).is_ok());

        // 寄存器地址或数值回显被改动（如本地串口回声干扰后错位）必须拒绝
        resp[4] = 0x5A;
        resp[5] = 0xA4;
        resp.truncate(6);
        with_crc(&mut resp);
        assert!(parse_response_frame(&resp, 1, 0x06, 0, Some(&req)).is_err());
    }

    #[test]
    fn parses_five_byte_modbus_exception() {
        // 旧固件不支持 0x0023：应回 `01 86 02 CRC`（5 字节，功能码 0x86、异常码 0x02）
        let mut exc = vec![0x01u8, 0x86, 0x02];
        with_crc(&mut exc);
        assert_eq!(exc.len(), 5);
        match parse_response_frame(&exc, 1, 0x06, 0, None) {
            Err(e) => {
                assert!(e.is_exception());
                assert!(e.is_unsupported());
            }
            Ok(_) => panic!("异常帧不应解析成功"),
        }

        // 异常帧 CRC 损坏时应报 BadFrame 而不是 Exception
        exc[4] ^= 0xFF;
        match parse_response_frame(&exc, 1, 0x06, 0, None) {
            Err(ModbusError::BadFrame(_)) => {}
            other => panic!("期望 BadFrame，得到 {other:?}"),
        }
    }

    #[test]
    fn parses_fc03_version_and_rejects_bad_crc() {
        let mut resp = vec![0x01u8, 0x03, 0x02, 0x01, 0x00];
        with_crc(&mut resp);
        assert_eq!(parse_response_frame(&resp, 1, 0x03, 1, None).unwrap(), vec![0x0100]);
        resp[5] ^= 0x01;
        assert!(parse_response_frame(&resp, 1, 0x03, 1, None).is_err());
    }
}
