//! 镜像流加密（协议 v3）：ChaCha20（RFC 8439：12 B nonce + 32 位块计数器）。
//! 块计数 = 字节偏移 // 64，同一函数加密/解密；
//! 与 Bootloader/Source/chacha20.c（bl_crypto_xor_stream）、tools/bl_flash.py 的 xor_stream 一致。
//! 换钥要两端同步并重烧 Bootloader。

use chacha20::ChaCha20;
use cipher::{KeyIvInit, StreamCipher, StreamCipherSeek};

/// 与 Bootloader/Source/chacha20.c 的 s_key 一致
pub const DEFAULT_UPDATE_KEY: [u8; 32] = [
    0x9f, 0x74, 0x0c, 0x24, 0x26, 0x94, 0x21, 0xaf, //
    0xd5, 0xd3, 0x8a, 0x01, 0x6d, 0xb4, 0x2f, 0x61, //
    0xd5, 0xb4, 0xa3, 0x39, 0xdd, 0x36, 0x5a, 0xc3, //
    0x05, 0xb9, 0xd6, 0x01, 0x2b, 0x3a, 0xe1, 0x37,
];

/// 与 Bootloader/Source/chacha20.c 的 s_nonce 一致
pub const DEFAULT_UPDATE_NONCE: [u8; 12] = [
    0x19, 0x24, 0x2e, 0x54, 0x44, 0xc9, 0x28, 0x63, //
    0xf4, 0x4a, 0xde, 0xc6,
];

/// 明文 ↔ 密文（XOR 流密码，两个方向同一个函数）
pub fn xor_stream(key: &[u8; 32], nonce: &[u8; 12], offset: usize, data: &mut [u8]) {
    let mut c = ChaCha20::new(key.into(), nonce.into());
    c.seek(offset as u64);
    c.apply_keystream(data);
}

/// `--key` 等价物：64 个十六进制字符（允许夹空白），32 字节密钥
pub fn parse_key_hex(s: &str) -> Result<[u8; 32], String> {
    let cleaned: String = s.chars().filter(|c| !c.is_whitespace()).collect();
    if cleaned.len() != 64 || !cleaned.chars().all(|c| c.is_ascii_hexdigit()) {
        return Err("密钥格式错误：需要 64 个十六进制字符".into());
    }
    let mut key = [0u8; 32];
    for (i, chunk) in cleaned.as_bytes().chunks(2).enumerate() {
        key[i] = u8::from_str_radix(std::str::from_utf8(chunk).unwrap(), 16)
            .map_err(|_| "密钥格式错误：需要 64 个十六进制字符".to_string())?;
    }
    Ok(key)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// README §5.3 黄金向量：DE AD BE EF 在偏移 0 处加密 = A4 81 27 BB
    #[test]
    fn readme_golden_vector() {
        let mut data = [0xDE, 0xAD, 0xBE, 0xEF];
        xor_stream(&DEFAULT_UPDATE_KEY, &DEFAULT_UPDATE_NONCE, 0, &mut data);
        assert_eq!(data, [0xA4, 0x81, 0x27, 0xBB]);
    }

    /// 偏移跨 ChaCha 块边界时仍与偏移 0 的密钥流互逆（加密两次还原）
    #[test]
    fn involution_and_offset() {
        let mut buf: Vec<u8> = (0..200u8).collect();
        let plain = buf.clone();
        let off = 64 * 5 + 13;
        xor_stream(&DEFAULT_UPDATE_KEY, &DEFAULT_UPDATE_NONCE, off, &mut buf);
        assert_ne!(buf, plain);
        xor_stream(&DEFAULT_UPDATE_KEY, &DEFAULT_UPDATE_NONCE, off, &mut buf);
        assert_eq!(buf, plain);
    }

    /// 与 Python 参考实现的偏移语义一致：第 2 块（偏移 64）的密文流
    /// 可由偏移 0 的流右移验证——用 involution 的对称性 + 128 B 块加密再解密检查
    #[test]
    fn block_boundary() {
        let mut whole: Vec<u8> = (0..128u8).collect();
        let plain = whole.clone();
        xor_stream(&DEFAULT_UPDATE_KEY, &DEFAULT_UPDATE_NONCE, 0, &mut whole);
        // 分两半按块偏移加密应得到同样结果（DATA 块独立加密的语义）
        let mut a = plain[..64].to_vec();
        let mut b = plain[64..].to_vec();
        xor_stream(&DEFAULT_UPDATE_KEY, &DEFAULT_UPDATE_NONCE, 0, &mut a);
        xor_stream(&DEFAULT_UPDATE_KEY, &DEFAULT_UPDATE_NONCE, 64, &mut b);
        assert_eq!([a.as_slice(), b.as_slice()].concat(), whole);
    }

    #[test]
    fn key_hex_roundtrip() {
        let hex = "9F740C24269421AFD5D38A016DB42F61D5B4A339DD365AC305B9D6012B3AE137";
        assert_eq!(parse_key_hex(hex).unwrap(), DEFAULT_UPDATE_KEY);
        assert_eq!(parse_key_hex(&hex.to_lowercase()).unwrap(), DEFAULT_UPDATE_KEY);
        assert!(parse_key_hex("1234").is_err());
        assert!(parse_key_hex("zz").is_err() || parse_key_hex("gg").is_err());
    }
}
