//! RS485 串口链路：一问一答，重发由调用方负责（README §3）。
//! 与 tools/bl_flash.py 的 BootloaderLink 行为一致：
//! 请求前清输入缓冲；应答必须 CMD = 请求|0x80 且 SEQ 回显，否则丢弃继续等；
//! 超时、ERR_FLASH、ERR_VERIFY 重发同一帧，其它非 OK 状态立即返回。

use crate::proto::{build_frame, is_response_for, FrameParser, Response, ST_EMPTY, ST_ERR_FLASH, ST_ERR_VERIFY};
use serialport::{ClearBuffer, DataBits, Parity, SerialPort, StopBits};
use std::io::{ErrorKind, Read, Write};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

/// 短轮询读超时：在外层 deadline 内反复读（对应 pyserial timeout=0.02）
const PORT_POLL: Duration = Duration::from_millis(20);

#[derive(Debug)]
pub enum LinkError {
    Io(String),
    /// request_retry 用尽次数仍无应答
    NoAnswer(String),
}

impl std::fmt::Display for LinkError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            LinkError::Io(m) => write!(f, "{m}"),
            LinkError::NoAnswer(m) => write!(f, "{m}"),
        }
    }
}

impl std::error::Error for LinkError {}

pub struct Link {
    port: Box<dyn SerialPort>,
}

impl Link {
    pub fn open(name: &str, baud: u32) -> Result<Link, LinkError> {
        let port = serialport::new(name, baud)
            .data_bits(DataBits::Eight)
            .parity(Parity::None)
            .stop_bits(StopBits::One)
            .timeout(PORT_POLL)
            .open()
            .map_err(|e| LinkError::Io(format!("打开串口 {name} 失败：{e}")))?;
        std::thread::sleep(Duration::from_millis(50));
        let _ = port.clear(ClearBuffer::Input);
        Ok(Link { port })
    }

    /// 发一帧并等对应应答；超时返回 Ok(None)；cancel 置位时立即中断返回 Err("已取消")。
    pub fn request(
        &mut self,
        cmd: u8,
        seq: u8,
        payload: &[u8],
        timeout: Duration,
        cancel: Option<&AtomicBool>,
    ) -> Result<Option<Response>, LinkError> {
        if let Some(c) = cancel {
            if c.load(Ordering::Relaxed) {
                return Err(LinkError::Io("已取消".into()));
            }
        }
        let frame = build_frame(cmd, seq, payload);
        let _ = self.port.clear(ClearBuffer::Input);
        self.port
            .write_all(&frame)
            .map_err(|e| LinkError::Io(format!("串口写入失败：{e}")))?;
        self.port
            .flush()
            .map_err(|e| LinkError::Io(format!("串口写入失败：{e}")))?;

        let deadline = Instant::now() + timeout;
        let mut parser = FrameParser::default();
        let mut chunk = [0u8; 64];
        loop {
            if let Some(c) = cancel {
                if c.load(Ordering::Relaxed) {
                    return Err(LinkError::Io("已取消".into()));
                }
            }
            let now = Instant::now();
            if now >= deadline {
                return Ok(None);
            }
            match self.port.read(&mut chunk) {
                Ok(n) if n > 0 => parser.feed(&chunk[..n]),
                Ok(_) => {}
                Err(ref e) if e.kind() == ErrorKind::TimedOut || e.kind() == ErrorKind::WouldBlock => {}
                Err(e) => return Err(LinkError::Io(format!("串口读取失败：{e}"))),
            }
            while let Some((rcmd, rseq, rpayload)) = parser.pop_frame() {
                if is_response_for(rcmd, cmd) && rseq == seq {
                    if rpayload.is_empty() {
                        return Ok(Some(Response { status: ST_EMPTY, extra: Vec::new() }));
                    }
                    return Ok(Some(Response {
                        status: rpayload[0],
                        extra: rpayload[1..].to_vec(),
                    }));
                }
                // 不匹配的帧：丢弃继续等
            }
        }
    }

    /// 带重发的请求：超时、Flash 擦写失败、回读不一致时重发同一帧。
    /// 返回 Ok((status, extra))（status 可非 0，由调用方判断）；
    /// Err(NoAnswer) = 次数用尽仍无应答；取消时返回 Io("已取消")。
    pub fn request_retry(
        &mut self,
        cmd: u8,
        seq: u8,
        payload: &[u8],
        timeout: Duration,
        attempts: u32,
        cancel: Option<&AtomicBool>,
    ) -> Result<(u8, Vec<u8>), LinkError> {
        let mut last: Option<(u8, Vec<u8>)> = None;
        for _ in 0..attempts {
            if let Some(c) = cancel {
                if c.load(Ordering::Relaxed) {
                    return Err(LinkError::Io("已取消".into()));
                }
            }
            match self.request(cmd, seq, payload, timeout, cancel)? {
                None => {
                    last = None;
                }
                Some(resp) => {
                    let st = resp.status;
                    // OK 或不可重试的错误（如 ERR_RANGE）：立即返回；可重试错误记录后重发
                    if st != ST_ERR_FLASH && st != ST_ERR_VERIFY {
                        return Ok((st, resp.extra));
                    }
                    last = Some((st, resp.extra));
                    std::thread::sleep(Duration::from_millis(50));
                }
            }
        }
        match last {
            Some((st, extra)) => Ok((st, extra)),
            None => Err(LinkError::NoAnswer(
                "设备无应答（多次重试仍超时）".to_string(),
            )),
        }
    }
}
