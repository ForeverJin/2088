//! 升级会话：PING → BEGIN → 逐块 DATA（128 B 密文，SEQ 取块数低 8 位滚动）→ END。
//! 镜像只认 `.enc` 预加密升级文件（直传密文，工具不含密钥，解密在 Bootloader 内完成）。
//! 超时/重发/会话恢复与 tools/bl_flash.py 一致：
//! PING 1 s × 3；BEGIN 1.5 s × 5；DATA 2 s × 5；END 5 s × 5；
//! DATA 收到 ERR_LEN/ERR_RANGE/ERR_STATE（设备中途复位）时重新 BEGIN 从块 0 继续（最多 3 次）。

use crate::image::APP_SIZE;
use crate::link::Link;
use crate::proto::{self, status_text};
use serde::Serialize;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

/// 协议 v2：DATA 负载 128 B（CH340 对 264 B 以上长帧会插杂散字节）
pub const BLOCK_SIZE: usize = 128;

const PING_TIMEOUT: Duration = Duration::from_millis(1000);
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
    Error { message: String },
}

#[derive(Debug, Clone, Serialize)]
pub struct PingInfo {
    pub proto_ver: u8,
    pub slot_pages: u16,
}

fn cancelled(cancel: &AtomicBool) -> bool {
    cancel.load(Ordering::Relaxed)
}

/// PING：确认设备在升级模式并取协议版本、应用区页数（3 次重试）
pub fn ping(link: &mut Link) -> Result<PingInfo, String> {
    ping_retry(link, PING_ATTEMPTS)
}

/// 探测用轻量 PING：单次尝试（连接检测/保活用，不拖 3 s）
pub fn ping_probe(link: &mut Link) -> Result<PingInfo, String> {
    ping_retry(link, 1)
}

fn ping_retry(link: &mut Link, attempts: u32) -> Result<PingInfo, String> {
    let (st, extra) = link
        .request_retry(proto::CMD_PING, 0, &[], PING_TIMEOUT, attempts, None)
        .map_err(|e| e.to_string())?;
    if st != proto::ST_OK {
        return Err(format!("PING 失败：{}", status_text(st)));
    }
    if extra.len() < 3 {
        return Err("PING 应答缺少附加数据".into());
    }
    Ok(PingInfo {
        proto_ver: extra[0],
        slot_pages: (extra[1] as u16) | ((extra[2] as u16) << 8),
    })
}

/// BEGIN + 逐块 DATA + END（不含 PING，见 ping()）。
/// ciphertext 为 .enc 预加密升级文件的密文（直传，工具不含密钥，解密在 Bootloader 内完成）；
/// end_crc 为 .enc 文件头里保存的明文 CRC32；emit 每块推一次 Progress 事件。
pub fn write_image(
    link: &mut Link,
    ciphertext: &[u8],
    end_crc: u32,
    cancel: &AtomicBool,
    emit: &dyn Fn(FlashEvent),
) -> Result<(), String> {
    if ciphertext.is_empty() || ciphertext.len() > APP_SIZE {
        return Err(format!("镜像长度 {} 超出应用区（1..{:#x}）", ciphertext.len(), APP_SIZE));
    }
    let crc = end_crc;

    let begin = |link: &mut Link| -> Result<(), String> {
        let (st, _) = link
            .request_retry(
                proto::CMD_BEGIN,
                0,
                &(ciphertext.len() as u32).to_le_bytes(),
                BEGIN_TIMEOUT,
                ATTEMPTS,
                Some(cancel),
            )
            .map_err(|e| e.to_string())?;
        if st != proto::ST_OK {
            return Err(format!("BEGIN 失败：{}", status_text(st)));
        }
        Ok(())
    };

    emit(FlashEvent::Stage { stage: "begin".into() });
    begin(link)?;

    let blocks = (ciphertext.len() + BLOCK_SIZE - 1) / BLOCK_SIZE;
    let t0 = Instant::now();
    let mut idx = 0usize;
    let mut restarts = 0u32;
    while idx < blocks {
        if cancelled(cancel) {
            return Err("已取消：设备仍在升级模式，可复位返回旧固件".into());
        }
        let start = idx * BLOCK_SIZE;
        let end = ((idx + 1) * BLOCK_SIZE).min(ciphertext.len());
        let chunk = &ciphertext[start..end]; // 已是密文，直传（协议 v3）

        let (st, _) = link
            .request_retry(
                proto::CMD_DATA,
                idx as u8,
                chunk,
                DATA_TIMEOUT,
                ATTEMPTS,
                Some(cancel),
            )
            .map_err(|e| e.to_string())?;
        if matches!(
            st,
            proto::ST_ERR_LEN | proto::ST_ERR_RANGE | proto::ST_ERR_STATE
        ) && restarts < MAX_RESTARTS
        {
            // 设备中途复位过（会话/块序号丢失）：重新 BEGIN 后从块 0 继续；
            // 已写块会被重写一遍相同内容（幂等），只是多花几秒
            restarts += 1;
            emit(FlashEvent::Log {
                message: "会话丢失，重新 BEGIN 后从块 0 继续".into(),
            });
            begin(link)?;
            idx = 0;
            continue;
        }
        if st != proto::ST_OK {
            return Err(format!("块 {idx} 写入失败：{}", status_text(st)));
        }
        idx += 1;
        emit(FlashEvent::Progress {
            block: idx as u32,
            total: blocks as u32,
            elapsed_ms: t0.elapsed().as_millis() as u64,
        });
    }

    emit(FlashEvent::Stage { stage: "end".into() });
    let mut end_payload = Vec::with_capacity(8);
    end_payload.extend_from_slice(&(ciphertext.len() as u32).to_le_bytes());
    end_payload.extend_from_slice(&crc.to_le_bytes());
    let (st, _) = link
        .request_retry(proto::CMD_END, 0, &end_payload, END_TIMEOUT, ATTEMPTS, Some(cancel))
        .map_err(|e| e.to_string())?;
    if st != proto::ST_OK {
        return Err(format!("END 提交失败：{}", status_text(st)));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// END 负载口径：TOTAL_LEN + 明文 CRC32，均 u32 LE（README §5）
    #[test]
    fn end_payload_layout() {
        let data = vec![0xDE, 0xAD, 0xBE, 0xEF];
        let crc = crc32fast::hash(&data);
        let mut payload = Vec::new();
        payload.extend_from_slice(&(data.len() as u32).to_le_bytes());
        payload.extend_from_slice(&crc.to_le_bytes());
        assert_eq!(payload.len(), 8);
        assert_eq!(payload[0], 4);
        // zlib.crc32(b"\xde\xad\xbe\xef") = 0x7C9CA35A（README §5.3）
        assert_eq!(crc, 0x7C9C_A35A);
    }

    /// 块数计算与 bl_flash.py 一致：len=1 → 1 块；len=128 → 1 块；len=129 → 2 块
    #[test]
    fn block_count() {
        assert_eq!((1 + BLOCK_SIZE - 1) / BLOCK_SIZE, 1);
        assert_eq!((128 + BLOCK_SIZE - 1) / BLOCK_SIZE, 1);
        assert_eq!((129 + BLOCK_SIZE - 1) / BLOCK_SIZE, 2);
    }
}
