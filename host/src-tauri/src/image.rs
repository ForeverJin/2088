//! 固件升级包加载与本地校验：host 工具只认 `.enc` 升级文件。
//! .enc = 头 + 预加密数据流，由仓库根 build_release.bat（tools/build_release.py）生成；
//! 工具直传数据、不含密钥，解密在 Bootloader 内完成。
//! 所有结构/长度检查都必须在碰设备（发 0x0022）之前完成。

pub const APP_SIZE: usize = 0xDC00;

/// `.enc` 分发文件：16 B 基础头（可向后扩展）+ 数据流。
/// 基础头（小端）：b"ENC1" | format=1 u16 | header_size=16 u16 |
/// total_len u32（字节数） | crc32 u32（提交时校验用的 CRC32）。
/// 错误文案直接面向最终用户：不得出现“加密/密文/预加密/密钥/镜像”等内部术语。
#[derive(Debug)]
pub struct EncImage {
    pub ciphertext: Vec<u8>,
    pub total_len: u32,
    pub crc32: u32,
}

const HEADER_MIN: usize = 16;

pub fn load_enc(bytes: &[u8]) -> Result<EncImage, String> {
    if bytes.len() < HEADER_MIN {
        return Err("固件升级包文件不完整，请重新获取 .enc 升级包".into());
    }
    if &bytes[0..4] != b"ENC1" {
        return Err("文件不是有效的 .enc 固件升级包".into());
    }
    let fmt_ver = u16::from_le_bytes([bytes[4], bytes[5]]);
    let header_size = u16::from_le_bytes([bytes[6], bytes[7]]) as usize;
    if fmt_ver != 1 || header_size < HEADER_MIN {
        return Err("固件升级包格式不受支持，请确认升级包来源".into());
    }
    // 必须先判上界再切片，畸形 header_size 不能引发越界 panic
    if header_size > bytes.len() {
        return Err("固件升级包文件不完整，请重新获取 .enc 升级包".into());
    }

    let total_len = u32::from_le_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
    let crc32 = u32::from_le_bytes([bytes[12], bytes[13], bytes[14], bytes[15]]);
    if total_len == 0 || (total_len as u64) > APP_SIZE as u64 {
        return Err("固件升级包大小无效，不适用于本设备".into());
    }

    let body = &bytes[header_size..];
    if body.len() != total_len as usize {
        return Err("固件升级包文件不完整（长度不符），请重新获取".into());
    }
    Ok(EncImage {
        ciphertext: body.to_vec(),
        total_len,
        crc32,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// 头字段口径（与 tools/build_release.py 的 struct.pack("<4sHHII", ...) 一致）
    fn make_file(header_size: u16, total_len: u32, body: &[u8]) -> Vec<u8> {
        let mut file = Vec::new();
        file.extend_from_slice(b"ENC1");
        file.extend_from_slice(&1u16.to_le_bytes());
        file.extend_from_slice(&header_size.to_le_bytes());
        file.extend_from_slice(&total_len.to_le_bytes());
        file.extend_from_slice(&0x7C9C_A35Au32.to_le_bytes());
        while file.len() < header_size as usize {
            file.push(0);
        }
        file.extend_from_slice(body);
        file
    }

    #[test]
    fn enc_header_roundtrip() {
        let ct = vec![0xA4, 0x81, 0x27, 0xBB];
        let file = make_file(16, 4, &ct);
        let img = load_enc(&file).unwrap();
        assert_eq!(img.total_len, 4);
        assert_eq!(img.crc32, 0x7C9C_A35A);
        assert_eq!(img.ciphertext, ct);
    }

    /// 支持向后扩展头（header_size > 16）：跳过扩展字节取数据区
    #[test]
    fn accepts_extended_header() {
        let body = vec![1, 2, 3];
        let file = make_file(20, 3, &body);
        let img = load_enc(&file).unwrap();
        assert_eq!(img.ciphertext, body);
    }

    #[test]
    fn enc_rejects_garbage() {
        assert!(load_enc(b"not an enc file at all").is_err());
        assert!(load_enc(b"").is_err());
        assert!(load_enc(&make_file(16, 4, &[1, 2])).is_err());
    }

    /// 畸形 header_size 大于文件长度：必须返回 Err，绝不能切片越界 panic
    #[test]
    fn rejects_oversized_header_size_without_panic() {
        let mut file = Vec::new();
        file.extend_from_slice(b"ENC1");
        file.extend_from_slice(&1u16.to_le_bytes());
        file.extend_from_slice(&100u16.to_le_bytes()); // 文件只有 16 B，头却声称 100 B
        file.extend_from_slice(&0u32.to_le_bytes());
        file.extend_from_slice(&0u32.to_le_bytes());
        assert_eq!(file.len(), 16);
        assert!(load_enc(&file).is_err());

        let max_hdr = make_file(u16::MAX, 1, &[]); // header_size=65535，文件仅 16 B
        assert!(load_enc(&max_hdr).is_err());
    }

    /// total_len 为 0 或超出应用区容量必须在本地直接拒绝（不能等设备进了升级模式才发现）
    #[test]
    fn rejects_invalid_total_len_before_touching_device() {
        assert!(load_enc(&make_file(16, 0, &[])).is_err());
        assert!(load_enc(&make_file(16, (APP_SIZE + 1) as u32, &vec![0u8; APP_SIZE + 1])).is_err());
        assert!(load_enc(&make_file(16, u32::MAX, &[])).is_err());
        assert!(load_enc(&make_file(16, APP_SIZE as u32, &vec![0xFFu8; APP_SIZE])).is_ok());
    }

    /// 客户可见错误文案不得泄露加密概念或内部工具名
    #[test]
    fn error_messages_are_customer_neutral() {
        let bad_cases = [
            load_enc(b"").unwrap_err(),
            load_enc(b"0123456789abcdef").unwrap_err(),
            load_enc(&make_file(100, 1, &[])).unwrap_err(),
            load_enc(&make_file(16, 0, &[])).unwrap_err(),
            load_enc(&make_file(16, 4, &[1, 2])).unwrap_err(),
        ];
        for msg in bad_cases {
            for banned in ["加密", "密文", "预加密", "密钥", "镜像", "host"] {
                assert!(!msg.contains(banned), "错误文案含禁用词 {banned}: {msg}");
            }
        }
    }
}
