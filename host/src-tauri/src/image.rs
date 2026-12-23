//! 固件镜像加载：.hex（Intel HEX，数据基址必须等于应用区起始 0x08002000，
//! 记录间空隙按 0xFF 填充）与 .bin（从应用区起始算）。
//! 行为与 tools/bl_flash.py 的 load_image 一致。

pub const APP_BASE: u32 = 0x0800_2000;
pub const APP_SIZE: usize = 0xDC00;

#[derive(Debug)]
pub enum ImageError {
    NotHexLine(String),
    HexChecksum(String),
    NoData,
    BaseMismatch(u32),
}

impl std::fmt::Display for ImageError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ImageError::NotHexLine(s) => write!(f, "非 Intel HEX 行: {s}"),
            ImageError::HexChecksum(s) => write!(f, "HEX 记录校验和错误: {s}"),
            ImageError::NoData => write!(f, "HEX 中没有数据记录"),
            ImageError::BaseMismatch(lo) => write!(
                f,
                "HEX 基址 0x{lo:08X} 不是应用区起始 0x{APP_BASE:08X}（应用工程 IROM 必须重定位到 0x08002000）"
            ),
        }
    }
}

impl std::error::Error for ImageError {}

fn from_hex_pair(hi: u8, lo: u8) -> Option<u8> {
    let hi = (hi as char).to_digit(16)? as u8;
    let lo = (lo as char).to_digit(16)? as u8;
    Some((hi << 4) | lo)
}

fn parse_hex(text: &str) -> Result<Vec<u8>, ImageError> {
    let mut data: std::collections::BTreeMap<u32, u8> = std::collections::BTreeMap::new();
    let mut upper: u32 = 0;
    for line in text.lines() {
        let line = line.trim();
        if line.is_empty() {
            continue;
        }
        let rest = line.strip_prefix(':').ok_or_else(|| ImageError::NotHexLine(line.chars().take(24).collect()))?;
        let rb = rest.as_bytes();
        // 最短合法记录：count + addr + rectype + 校验和 = 5 字节
        if rb.len() % 2 != 0 || rb.len() / 2 < 5 {
            return Err(ImageError::NotHexLine(line.chars().take(24).collect()));
        }
        let mut raw = Vec::with_capacity(rb.len() / 2);
        for i in (0..rb.len()).step_by(2) {
            let b = from_hex_pair(rb[i], rb[i + 1])
                .ok_or_else(|| ImageError::NotHexLine(line.chars().take(24).collect()))?;
            raw.push(b);
        }
        let sum = raw.iter().fold(0u8, |a, b| a.wrapping_add(*b));
        if sum != 0 {
            return Err(ImageError::HexChecksum(line.chars().take(24).collect()));
        }
        let count = raw[0] as usize;
        let addr = ((raw[1] as u16) << 8) | raw[2] as u16;
        let rectype = raw[3];
        let payload = &raw[4..(4 + count).min(raw.len())];
        match rectype {
            0x00 => {
                for (i, &b) in payload.iter().enumerate() {
                    data.insert(upper + addr as u32 + i as u32, b);
                }
            }
            0x01 => break,
            0x04 => {
                upper = ((payload[0] as u32) << 8 | payload[1] as u32) << 16;
            }
            0x02 => {
                upper = ((payload[0] as u32) << 8 | payload[1] as u32) << 4;
            }
            // 其它记录类型（如 05 起始地址）忽略
            _ => {}
        }
    }
    if data.is_empty() {
        return Err(ImageError::NoData);
    }
    let lo = *data.keys().next().unwrap();
    let hi = *data.keys().next_back().unwrap();
    if lo != APP_BASE {
        return Err(ImageError::BaseMismatch(lo));
    }
    let mut out = vec![0xFFu8; (hi - lo + 1) as usize];
    for (addr, &b) in data.iter() {
        out[(addr - lo) as usize] = b;
    }
    Ok(out)
}

/// 按扩展名分发：.hex 走 Intel HEX 解析，其余（.bin）原样返回
pub fn load_image(file_name: &str, bytes: &[u8]) -> Result<Vec<u8>, ImageError> {
    if file_name.to_ascii_lowercase().ends_with(".hex") {
        parse_hex(&String::from_utf8_lossy(bytes))
    } else {
        Ok(bytes.to_vec())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// 生成一条合法 Intel HEX 记录（自动补校验和）
    fn hex_record(rectype: u8, addr: u16, payload: &[u8]) -> String {
        let mut raw = vec![payload.len() as u8, (addr >> 8) as u8, (addr & 0xFF) as u8, rectype];
        raw.extend_from_slice(payload);
        let sum = raw.iter().fold(0u8, |a, b| a.wrapping_add(*b));
        let checksum = ((0x100u16 - sum as u16) & 0xFF) as u8;
        let mut s = String::from(":");
        for b in raw.iter().chain(std::iter::once(&checksum)) {
            s += &format!("{b:02X}");
        }
        s
    }

    /// 含空隙的 HEX：0x08002000 起 4 字节 + 空隙（0xFF 填充）+ 0x08002102 起 2 字节
    #[test]
    fn hex_load_with_gap() {
        let upper = hex_record(0x04, 0x0000, &[0x08, 0x00]); // 上界 0x08000000
        let rec1 = hex_record(0x00, 0x2000, &[0xDE, 0xAD, 0xBE, 0xEF]);
        let rec2 = hex_record(0x00, 0x2102, &[0x01, 0x02]);
        let eof = hex_record(0x01, 0x0000, &[]);
        let text = format!("{upper}\n{rec1}\n{rec2}\n{eof}\n");
        let img = load_image("fw.hex", text.as_bytes()).unwrap();
        assert_eq!(img.len(), 0x104); // [0x2000, 0x2103]
        assert_eq!(&img[..4], &[0xDE, 0xAD, 0xBE, 0xEF]);
        assert_eq!(img[4], 0xFF);
        assert_eq!(&img[0x102..], &[0x01, 0x02]);
    }

    /// 基址不是 0x08002000 时报错（文案见 Display）
    #[test]
    fn hex_base_mismatch() {
        let upper = hex_record(0x04, 0x0000, &[0x08, 0x00]);
        let rec = hex_record(0x00, 0x3000, &[0x55]);
        let eof = hex_record(0x01, 0x0000, &[]);
        let text = format!("{upper}\n{rec}\n{eof}\n");
        match load_image("fw.hex", text.as_bytes()) {
            Err(ImageError::BaseMismatch(0x0800_3000)) => {}
            other => panic!("期望 BaseMismatch，得到 {other:?}"),
        }
    }

    /// 校验和错误的记录要报错
    #[test]
    fn hex_bad_checksum() {
        let bad = ":04000000DEADBEEF00"; // 校验和故意错
        match load_image("fw.hex", bad.as_bytes()) {
            Err(ImageError::HexChecksum(_)) => {}
            other => panic!("期望 HexChecksum，得到 {other:?}"),
        }
    }

    /// .bin 原样返回
    #[test]
    fn bin_passthrough() {
        let img = load_image("fw.bin", &[1, 2, 3]).unwrap();
        assert_eq!(img, vec![1, 2, 3]);
    }
}
