//! 固件镜像加载：host 工具只认 `.enc` 预加密升级文件。
//! .enc = 16 B 头 + ChaCha20 密文流，由仓库根 build_release.bat（tools/build_release.py）生成；
//! 工具直传密文、不含密钥，解密在 Bootloader 内完成。
//! 明文 .hex/.bin 属内部文件，请用 tools/bl_flash.py（内部工具，含密钥）。

pub const APP_SIZE: usize = 0xDC00;

/// .enc 预加密升级文件（协议 v3 分发格式）：16 B 头 + ChaCha20 密文流。
/// 头（小端）：b"ENC1" | format=1 u16 | header_size=16 u16 |
/// total_len u32（明文/密文等长） | crc32 u32（解密后明文的 CRC32，END 用）。
#[derive(Debug)]
pub struct EncImage {
    pub ciphertext: Vec<u8>,
    pub total_len: u32,
    pub crc32: u32,
}

/// 解析 .enc 文件原始字节；密文按镜像偏移原样返回，由 flash 层直传
pub fn load_enc(bytes: &[u8]) -> Result<EncImage, String> {
    if bytes.len() < 16 {
        return Err(".enc 文件过短（缺少 ENC1 头）".into());
    }
    if &bytes[0..4] != b"ENC1" {
        return Err(".enc 文件缺少 ENC1 头（不是预加密升级文件）".into());
    }
    let fmt_ver = u16::from_le_bytes([bytes[4], bytes[5]]);
    let header_size = u16::from_le_bytes([bytes[6], bytes[7]]) as usize;
    if fmt_ver != 1 || header_size < 16 {
        return Err(format!(".enc 头版本不支持（format={fmt_ver}, header={header_size}）"));
    }
    let total_len = u32::from_le_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
    let crc32 = u32::from_le_bytes([bytes[12], bytes[13], bytes[14], bytes[15]]);
    let body = &bytes[header_size..];
    if body.len() as u32 != total_len {
        return Err(format!(
            ".enc 密文长度 {} 与头声明的 {} 不符",
            body.len(),
            total_len
        ));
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
    #[test]
    fn enc_header_roundtrip() {
        let ct = vec![0xA4, 0x81, 0x27, 0xBB];
        let mut file = Vec::new();
        file.extend_from_slice(b"ENC1");
        file.extend_from_slice(&1u16.to_le_bytes());
        file.extend_from_slice(&16u16.to_le_bytes());
        file.extend_from_slice(&4u32.to_le_bytes());
        file.extend_from_slice(&0x7C9C_A35Au32.to_le_bytes());
        file.extend_from_slice(&ct);
        let img = load_enc(&file).unwrap();
        assert_eq!(img.total_len, 4);
        assert_eq!(img.crc32, 0x7C9C_A35A);
        assert_eq!(img.ciphertext, ct);
    }

    #[test]
    fn enc_rejects_garbage() {
        assert!(load_enc(b"not an enc file at all").is_err());
        assert!(load_enc(b"").is_err());
        // 长度不符：头声明 4 字节，实际 2 字节
        let mut file = Vec::new();
        file.extend_from_slice(b"ENC1");
        file.extend_from_slice(&1u16.to_le_bytes());
        file.extend_from_slice(&16u16.to_le_bytes());
        file.extend_from_slice(&4u32.to_le_bytes());
        file.extend_from_slice(&0u32.to_le_bytes());
        file.extend_from_slice(&[1, 2]);
        assert!(load_enc(&file).is_err());
    }
}
