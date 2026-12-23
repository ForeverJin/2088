//! Bootloader 帧编解码：`AA 55 | CMD | SEQ | LEN(LE16) | PAYLOAD | CRC16(LE16)`。
//! CRC16 为 Modbus 口径（反射多项式 0xA001，初值 0xFFFF，无结果异或），
//! 覆盖 CMD 到 PAYLOAD 末尾（不含 AA 55）。
//! 与 Bootloader/Source/bl_proto.c、tools/bl_flash.py 一致；协议版本 v3。

pub const SOF: [u8; 2] = [0xAA, 0x55];
pub const RSP_FLAG: u8 = 0x80;
pub const MAX_PAYLOAD: usize = 128;

pub const CMD_PING: u8 = 0x01;
pub const CMD_BEGIN: u8 = 0x02;
pub const CMD_DATA: u8 = 0x03;
pub const CMD_END: u8 = 0x04;
pub const CMD_REBOOT: u8 = 0x05;

pub const ST_OK: u8 = 0x00;
pub const ST_ERR_CMD: u8 = 0x01;
pub const ST_ERR_LEN: u8 = 0x02;
pub const ST_ERR_RANGE: u8 = 0x03;
pub const ST_ERR_FLASH: u8 = 0x04;
pub const ST_ERR_VERIFY: u8 = 0x05;
pub const ST_ERR_CRC: u8 = 0x06;
pub const ST_ERR_STATE: u8 = 0x07;
pub const ST_ERR_IMAGE: u8 = 0x08;

/// 应答里空负载视为 0xFF（与 bl_flash.py 一致）
pub const ST_EMPTY: u8 = 0xFF;

/// Modbus CRC16（0xA001 反射、初值 0xFFFF），Bootloader 的 bl_crc16 与 Modbus RTU 都用它
pub fn crc16(data: &[u8]) -> u16 {
    let mut crc: u16 = 0xFFFF;
    for &b in data {
        crc ^= b as u16;
        for _ in 0..8 {
            crc = if crc & 1 != 0 { (crc >> 1) ^ 0xA001 } else { crc >> 1 };
        }
    }
    crc
}

pub fn build_frame(cmd: u8, seq: u8, payload: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(8 + payload.len());
    out.extend_from_slice(&SOF);
    out.push(cmd);
    out.push(seq);
    out.push((payload.len() & 0xFF) as u8);
    out.push(((payload.len() >> 8) & 0xFF) as u8);
    out.extend_from_slice(payload);
    let crc = crc16(&out[2..]);
    out.push(crc as u8);
    out.push((crc >> 8) as u8);
    out
}

/// 应答：CMD = 请求 CMD | 0x80，SEQ 原样回显，负载以 STATUS 开头
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Response {
    pub status: u8,
    pub extra: Vec<u8>,
}

impl Response {
    pub fn is_ok(&self) -> bool {
        self.status == ST_OK
    }
}

pub fn is_response_for(frame_cmd: u8, req_cmd: u8) -> bool {
    frame_cmd == (req_cmd | RSP_FLAG)
}

/// 流式帧解析：feed() 收字节流，pop_frame() 取完整帧。
/// 坏帧（CRC 错）从下一字节重新找同步头；LEN > 128 的帧直接丢弃（README §4）。
#[derive(Default)]
pub struct FrameParser {
    buf: Vec<u8>,
}

impl FrameParser {
    pub fn feed(&mut self, chunk: &[u8]) {
        self.buf.extend_from_slice(chunk);
        // 防御：正常帧最长 136 B，垃圾堆积到上限时整体清空重新同步
        if self.buf.len() > 4096 {
            self.buf.clear();
        }
    }

    /// 取出一帧 (cmd, seq, payload)；无完整帧返回 None
    pub fn pop_frame(&mut self) -> Option<(u8, u8, Vec<u8>)> {
        loop {
            let pos = self.buf.windows(2).position(|w| w == SOF);
            match pos {
                None => {
                    // 保留最后一个字节（可能是 AA 的前半）
                    if !self.buf.is_empty() {
                        let last = self.buf.len() - 1;
                        self.buf.drain(0..last);
                    }
                    return None;
                }
                Some(0) => {}
                Some(i) => {
                    self.buf.drain(0..i);
                }
            }
            if self.buf.len() < 6 {
                return None;
            }
            let plen = (self.buf[4] as usize) | ((self.buf[5] as usize) << 8);
            if plen > MAX_PAYLOAD {
                self.buf.drain(0..1);
                continue;
            }
            let total = 6 + plen + 2;
            if self.buf.len() < total {
                return None;
            }
            let stored = u16::from_le_bytes([self.buf[6 + plen], self.buf[7 + plen]]);
            if crc16(&self.buf[2..6 + plen]) != stored {
                self.buf.drain(0..1); // 坏帧：从下一个字节重新找同步头
                continue;
            }
            let cmd = self.buf[2];
            let seq = self.buf[3];
            let payload = self.buf[6..6 + plen].to_vec();
            self.buf.drain(0..total);
            return Some((cmd, seq, payload));
        }
    }
}

/// 面向用户的错误原因说明（客户口径：不出现加密/密文/镜像等术语）
pub fn status_text(st: u8) -> &'static str {
    match st {
        ST_OK => "正常",
        ST_ERR_CMD => "不支持的指令",
        ST_ERR_LEN => "数据长度不符",
        ST_ERR_RANGE => "数据位置或范围不符",
        ST_ERR_FLASH => "存储写入失败",
        ST_ERR_VERIFY => "写入回读不一致",
        ST_ERR_CRC => "升级包数据校验不符",
        ST_ERR_STATE => "设备未就绪（未建立写入会话）",
        ST_ERR_IMAGE => "固件内容不适用于本设备",
        ST_EMPTY => "设备返回空应答",
        _ => "未知状态",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// README §5.3 的 PING 请求实帧
    #[test]
    fn ping_request_golden() {
        assert_eq!(
            build_frame(CMD_PING, 0, &[]),
            vec![0xAA, 0x55, 0x01, 0x00, 0x00, 0x00, 0x01, 0xD8]
        );
    }

    /// README §5.3 未知命令实帧（注意：README 帧字节是 CMD=0xFF 带负载 01，
    /// 与其文字"0x7F"不一致；CRC 校验证明字节自洽，按字节为准）
    #[test]
    fn unknown_cmd_golden() {
        assert_eq!(
            build_frame(0xFF, 5, &[0x01]),
            vec![0xAA, 0x55, 0xFF, 0x05, 0x01, 0x00, 0x01, 0xA0, 0xD8]
        );
    }

    /// README §5.3 的 PING 应答实帧（STATUS=00, 版本=03, 页数=006E）
    #[test]
    fn ping_response_parse() {
        let bytes = [0xAA, 0x55, 0x81, 0x00, 0x04, 0x00, 0x00, 0x03, 0x6E, 0x00, 0x54, 0x43];
        let mut p = FrameParser::default();
        p.feed(&[0x37, 0x99]); // 垃圾前缀：应被跳过重同步
        p.feed(&bytes);
        assert_eq!(
            p.pop_frame(),
            Some((0x81, 0x00, vec![0x00, 0x03, 0x6E, 0x00]))
        );
        assert!(p.pop_frame().is_none());
    }

    /// 坏帧丢弃后从下一字节重新同步
    #[test]
    fn bad_crc_resync() {
        let mut bad = build_frame(CMD_PING, 0, &[]);
        let n = bad.len();
        bad[n - 1] ^= 0xFF; // 破坏 CRC
        let mut p = FrameParser::default();
        p.feed(&bad);
        p.feed(&build_frame(CMD_PING, 0, &[]));
        assert_eq!(p.pop_frame(), Some((CMD_PING, 0, vec![])));
        assert!(p.pop_frame().is_none());
    }

    /// 单字节逐个喂入也能正确组帧
    #[test]
    fn byte_by_byte_feed() {
        let frame = build_frame(CMD_PING, 0, &[]);
        let mut p = FrameParser::default();
        let mut got = None;
        for b in &frame {
            p.feed(&[*b]);
            if let Some(f) = p.pop_frame() {
                got = Some(f);
            }
        }
        assert_eq!(got, Some((CMD_PING, 0, vec![])));
    }

    /// CRC16 对照 Python zlib 实现（bl_flash.py 的 crc16）
    #[test]
    fn crc16_matches_reference() {
        // 01 00 00 00 的 Modbus CRC16 = 0xD801（低字节在前 → 01 D8，与 PING 实帧一致）
        assert_eq!(crc16(&[0x01, 0x00, 0x00, 0x00]), 0xD801);
        assert_eq!(crc16(&[]), 0xFFFF);
    }
}
