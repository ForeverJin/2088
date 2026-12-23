//! 升级会话：PING → BEGIN → 逐块 DATA（128 B 密文，SEQ 取块数低 8 位滚动）→ END。
//! 输入为 `.enc` 升级文件的数据体（已由 image.rs 剥离文件头，直传，工具不含密钥，解密在 Bootloader 内完成）。
//! 超时/重发/会话恢复与 tools/bl_flash.py 一致：
//! PING 1 s × 3；BEGIN 1.5 s × 5；DATA 2 s × 5；END 5 s × 5；
//! DATA 收到 ERR_LEN/ERR_RANGE/ERR_STATE（设备中途复位）时重新 BEGIN 从块 0 继续（最多 3 次）。
//! 面向用户的事件文案统一用“固件升级包”口径，不出现加密/密文/镜像/应用区等内部词。

use crate::image::APP_SIZE;
use crate::link::Link;
use crate::proto::{self, status_text};
use serde::Serialize;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

/// 协议 v2：DATA 负载 128 B（CH340 对 264 B 以上长帧会插杂散字节）
pub const BLOCK_SIZE: usize = 128;

const PING_TIMEOUT: Duration = Duration::from_millis(1000);
const PROBE_TIMEOUT: Duration = Duration::from_millis(600);
const PING_ATTEMPTS: u32 = 3;
const BEGIN_TIMEOUT: Duration = Duration::from_millis(1500);
const DATA_TIMEOUT: Duration = Duration::from_millis(2000);
const END_TIMEOUT: Duration = Duration::from_millis(5000);
const ATTEMPTS: u32 = 5;
const MAX_RESTARTS: u32 = 3;

/// 通过 Channel 推给前端的升级事件
#[derive(Debug, Clone, Serialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum FlashEvent {
    Stage { stage: String },
    Progress { block: u32, total: u32, elapsed_ms: u64 },
    Log { message: String },
    Done { message: String, elapsed_ms: u64 },
    Cancelled { message: String },
    Error { message: String },
}

/// 写会话失败分类：用户主动取消与真正故障分开，前端不再把取消打成红叉错误
#[derive(Debug)]
pub enum WriteError {
    Cancelled(String),
    Failed(String),
}

impl std::fmt::Display for WriteError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            WriteError::Cancelled(m) | WriteError::Failed(m) => write!(f, "{m}"),
        }
    }
}

impl From<String> for WriteError {
    fn from(s: String) -> Self {
        WriteError::Failed(s)
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct PingInfo {
    pub proto_ver: u8,
    pub slot_pages: u16,
}

fn cancelled(cancel: &AtomicBool) -> bool {
    cancel.load(Ordering::Relaxed)
}

fn cancel_message(ever_wrote_block: bool) -> String {
    if ever_wrote_block {
        "已取消升级：当前固件尚未写完，设备暂时不能正常使用，请重新发起完整升级以恢复".into()
    } else {
        "已取消升级（尚未写入固件数据），可直接重新发起升级".into()
    }
}

fn map_link_err(e: crate::link::LinkError, cancel: &AtomicBool, ever_wrote_block: bool) -> WriteError {
    if cancelled(cancel) {
        WriteError::Cancelled(cancel_message(ever_wrote_block))
    } else {
        WriteError::Failed(e.to_string())
    }
}

/// PING：确认设备在升级模式并取协议版本、应用区页数（3 次重试）
pub fn ping(link: &mut Link) -> Result<PingInfo, String> {
    ping_retry(link, PING_ATTEMPTS, PING_TIMEOUT, None).map_err(|e| e.to_string())
}

/// 探测用轻量 PING：单次尝试、600 ms 超时（连接检测/保活用，不拖慢轮询）
pub fn ping_probe(link: &mut Link) -> Result<PingInfo, String> {
    ping_retry(link, 1, PROBE_TIMEOUT, None).map_err(|e| e.to_string())
}

/// 可取消的 PING（刷写流程入口握手用，点取消立即退出）
pub fn ping_cancellable(link: &mut Link, cancel: &AtomicBool) -> Result<PingInfo, WriteError> {
    ping_retry(link, PING_ATTEMPTS, PING_TIMEOUT, Some(cancel))
}

fn ping_retry(
    link: &mut Link,
    attempts: u32,
    timeout: Duration,
    cancel: Option<&AtomicBool>,
) -> Result<PingInfo, WriteError> {
    let (st, extra) = match link.request_retry(proto::CMD_PING, 0, &[], timeout, attempts, cancel) {
        Ok(v) => v,
        Err(e) => {
            return Err(match cancel {
                Some(c) => map_link_err(e, c, false),
                None => WriteError::Failed(e.to_string()),
            });
        }
    };
    if st != proto::ST_OK {
        return Err(WriteError::Failed(format!("握手应答异常（{}）", status_text(st))));
    }
    if extra.len() < 3 {
        return Err(WriteError::Failed("握手应答数据不完整".into()));
    }
    Ok(PingInfo {
        proto_ver: extra[0],
        slot_pages: (extra[1] as u16) | ((extra[2] as u16) << 8),
    })
}

/// BEGIN + 逐块 DATA + END（不含 PING，见 ping()）。
/// ciphertext 为 `.enc` 升级文件的数据体（直传，解密在 Bootloader 内完成）；
/// end_crc 为 `.enc` 文件头里保存的提交校验 CRC32；emit 推阶段与进度事件。
pub fn write_image(
    link: &mut Link,
    ciphertext: &[u8],
    end_crc: u32,
    cancel: &AtomicBool,
    emit: &dyn Fn(FlashEvent),
) -> Result<(), WriteError> {
    if ciphertext.is_empty() || ciphertext.len() > APP_SIZE {
        return Err(WriteError::Failed("固件升级包大小无效，不适用于本设备".into()));
    }

    let begin = |link: &mut Link, ever_wrote: bool| -> Result<(), WriteError> {
        let (st, _) = link
            .request_retry(
                proto::CMD_BEGIN,
                0,
                &(ciphertext.len() as u32).to_le_bytes(),
                BEGIN_TIMEOUT,
                ATTEMPTS,
                Some(cancel),
            )
            .map_err(|e| map_link_err(e, cancel, ever_wrote))?;
        if st != proto::ST_OK {
            return Err(WriteError::Failed(format!(
                "准备写入失败（{}），请重新发起升级",
                status_text(st)
            )));
        }
        Ok(())
    };

    emit(FlashEvent::Stage { stage: "begin".into() });
    begin(link, false)?;

    emit(FlashEvent::Stage { stage: "data".into() });
    let blocks = ciphertext.len().div_ceil(BLOCK_SIZE);
    let t0 = Instant::now();
    let mut idx = 0usize;
    let mut restarts = 0u32;
    let mut ever_wrote_block = false;
    while idx < blocks {
        if cancelled(cancel) {
            return Err(WriteError::Cancelled(cancel_message(ever_wrote_block)));
        }
        let start = idx * BLOCK_SIZE;
        let end = ((idx + 1) * BLOCK_SIZE).min(ciphertext.len());
        let chunk = &ciphertext[start..end]; // 已是加密数据，直传（协议 v3）

        let (st, _) = link
            .request_retry(
                proto::CMD_DATA,
                idx as u8,
                chunk,
                DATA_TIMEOUT,
                ATTEMPTS,
                Some(cancel),
            )
            .map_err(|e| map_link_err(e, cancel, ever_wrote_block))?;
        if matches!(
            st,
            proto::ST_ERR_LEN | proto::ST_ERR_RANGE | proto::ST_ERR_STATE
        ) && restarts < MAX_RESTARTS
        {
            // 设备中途复位过（会话/块序号丢失）：重新 BEGIN 后从块 0 继续；
            // 已写块会被重写一遍相同内容（幂等），只是多花几秒
            restarts += 1;
            emit(FlashEvent::Log {
                message: "连接会话中断，正在重新建立并继续写入…".into(),
            });
            begin(link, ever_wrote_block)?;
            idx = 0;
            emit(FlashEvent::Progress {
                block: 0,
                total: blocks as u32,
                elapsed_ms: t0.elapsed().as_millis() as u64,
            });
            continue;
        }
        if st != proto::ST_OK {
            return Err(WriteError::Failed(format!(
                "第 {}/{} 部分写入失败（{}）。请重新发起升级以完成恢复",
                idx + 1,
                blocks,
                status_text(st)
            )));
        }
        ever_wrote_block = true;
        idx += 1;
        emit(FlashEvent::Progress {
            block: idx as u32,
            total: blocks as u32,
            elapsed_ms: t0.elapsed().as_millis() as u64,
        });
    }

    // END 一旦开始下发，设备随时可能已提交并复位；此处不再响应中途取消（只在进入 END 前检查一次），
    // 避免“设备其实已升级成功，上位机却报已取消”的误导。
    if cancelled(cancel) {
        return Err(WriteError::Cancelled(cancel_message(ever_wrote_block)));
    }
    emit(FlashEvent::Stage { stage: "end".into() });
    let mut end_payload = Vec::with_capacity(8);
    end_payload.extend_from_slice(&(ciphertext.len() as u32).to_le_bytes());
    end_payload.extend_from_slice(&end_crc.to_le_bytes());
    let (st, _) = link
        .request_retry(proto::CMD_END, 0, &end_payload, END_TIMEOUT, ATTEMPTS, None)
        .map_err(|e| {
            WriteError::Failed(format!(
                "{e}。设备可能仍在提交或已重启，请稍后重新连接确认状态"
            ))
        })?;
    if st != proto::ST_OK {
        return Err(WriteError::Failed(format!(
            "升级包提交校验未通过（{}）。设备当前固件未完成更新，请使用正确的升级包重新升级",
            status_text(st)
        )));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// END 负载口径：TOTAL_LEN + 提交 CRC32，均 u32 LE（Bootloader README §5）
    #[test]
    fn end_payload_layout() {
        let data = vec![0xDE, 0xAD, 0xBE, 0xEF];
        let crc = crc32fast::hash(&data);
        let mut payload = Vec::new();
        payload.extend_from_slice(&(data.len() as u32).to_le_bytes());
        payload.extend_from_slice(&crc.to_le_bytes());
        assert_eq!(payload.len(), 8);
        assert_eq!(payload[0], 4);
        assert_eq!(crc, 0x7C9C_A35A);
    }

    /// 块数计算与 bl_flash.py 一致：len=1 → 1 块；len=128 → 1 块；len=129 → 2 块
    #[test]
    fn block_count() {
        assert_eq!(1_usize.div_ceil(BLOCK_SIZE), 1);
        assert_eq!(128_usize.div_ceil(BLOCK_SIZE), 1);
        assert_eq!(129_usize.div_ceil(BLOCK_SIZE), 2);
    }

    #[test]
    fn cancel_messages_are_truthful_about_old_firmware() {
        let before = cancel_message(false);
        let after = cancel_message(true);
        assert!(before.contains("尚未写入"));
        assert!(after.contains("请重新发起完整升级"));
        for m in [before, after] {
            for banned in ["加密", "密文", "预加密", "密钥", "镜像"] {
                assert!(!m.contains(banned));
            }
        }
    }
}
