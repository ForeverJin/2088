#!/usr/bin/env python3
"""2088 Bootloader 有线升级上位机（自定义帧协议，帧格式与命令见 Bootloader/Include/bl_proto.h）。

协议 v3：DATA 负载为 ChaCha20 密文（密钥/nonce 见 DEFAULT_UPDATE_KEY/DEFAULT_UPDATE_NONCE，
须与 Bootloader/Source/chacha20.c 一致；--key 可换密钥），END 的 CRC32 是解密后明文的 CRC32。

用法示例：
    python tools/bl_flash.py --port COM5 --ping
    python tools/bl_flash.py --port COM5 flash App/MDK/Objects/2088.hex
    python tools/bl_flash.py --port COM5 --reboot

进入升级模式：断电，同时按住 KEY2 + KEY3 再上电（--ping 应有应答）；
应用区无有效镜像时上电也会自动停在升级模式。
默认 115200 8N1（与 Bootloader/Include/bl_uart.h 的 BL_UART_BAUD 一致）。
固件文件三种形态：
  - .enc（推荐，可外发）：build_release.py 产出的预加密文件，工具直传密文、不含密钥；
  - .hex（Intel HEX，基址必须等于 0x08002000）与 .bin：明文，发送时用内置密钥加密（内部调试用）。
"""

import argparse
import struct
import sys
import time
import zlib

try:
    import serial
except ImportError:  # pragma: no cover
    serial = None

SOF = b"\xAA\x55"
CMD_PING = 0x01
CMD_BEGIN = 0x02
CMD_DATA = 0x03
CMD_END = 0x04
CMD_REBOOT = 0x05
RSP_FLAG = 0x80

PAGE_SIZE = 512
BLOCK_SIZE = 128     # 协议 v2：DATA 负载上限 128 B（CH340 对 264 B 以上长帧会插杂散字节）
APP_BASE = 0x08002000
APP_SIZE = 0xDC00

# 协议 v3 镜像流加密密钥/nonce（与 Bootloader/Source/chacha20.c 的 s_key/s_nonce 一致；
# 换钥要两端同步并重烧 Bootloader）
DEFAULT_UPDATE_KEY = bytes.fromhex(
    "9f740c24269421afd5d38a016db42f61d5b4a339dd365ac305b9d6012b3ae137")
DEFAULT_UPDATE_NONCE = bytes.fromhex("19242e5444c92863f44adec6")

STATUS_TEXT = {
    0x00: "OK",
    0x01: "未知命令",
    0x02: "长度错误",
    0x03: "地址/长度越界",
    0x04: "Flash 擦写失败",
    0x05: "回读不一致",
    0x06: "镜像 CRC32 不符",
    0x07: "状态错误（未 BEGIN）",
    0x08: "镜像向量表不合理",
}


def crc16(data: bytes) -> int:
    """Modbus CRC16（多项式 0xA001 反射，初值 0xFFFF），与 Bootloader 的 bl_crc16 一致。"""
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc & 0xFFFF


def chacha20_block(key: bytes, counter: int, nonce: bytes) -> bytes:
    """RFC 8439 ChaCha20 块函数：返回 64 字节密钥流。"""
    mask = 0xFFFFFFFF

    def rotl(v: int, c: int) -> int:
        return ((v << c) | (v >> (32 - c))) & mask

    st = [0x61707865, 0x3320646E, 0x79622D32, 0x6B206574]
    st += list(struct.unpack("<8I", key))
    st += [counter] + list(struct.unpack("<3I", nonce))
    x = st[:]

    def qr(a: int, b: int, c: int, d: int):
        x[a] = (x[a] + x[b]) & mask; x[d] = rotl(x[d] ^ x[a], 16)
        x[c] = (x[c] + x[d]) & mask; x[b] = rotl(x[b] ^ x[c], 12)
        x[a] = (x[a] + x[b]) & mask; x[d] = rotl(x[d] ^ x[a], 8)
        x[c] = (x[c] + x[d]) & mask; x[b] = rotl(x[b] ^ x[c], 7)

    for _ in range(10):
        qr(0, 4, 8, 12); qr(1, 5, 9, 13); qr(2, 6, 10, 14); qr(3, 7, 11, 15)
        qr(0, 5, 10, 15); qr(1, 6, 11, 12); qr(2, 7, 8, 13); qr(3, 4, 9, 14)

    return struct.pack("<16I", *[(x[i] + st[i]) & mask for i in range(16)])


def xor_stream(key: bytes, nonce: bytes, offset: int, data: bytes) -> bytes:
    """镜像密文流：ChaCha 块计数 = 偏移 // 64；加密/解密同一函数，与 BL 的 bl_crypto_xor_stream 一致。"""
    out = bytearray(data)
    blk = offset // 64
    skip = offset % 64
    i = 0
    while i < len(out):
        ks = chacha20_block(key, blk, nonce)
        while skip < 64 and i < len(out):
            out[i] ^= ks[skip]
            i += 1
            skip += 1
        skip = 0
        blk += 1
    return bytes(out)


ENC_MAGIC = b"ENC1"


def load_enc(path: str):
    """读取 .enc 预加密升级文件（16 B 头 + 密文流），返回 (密文, 总长, 明文CRC32)。

    头（小端）：b"ENC1" | format=1 u16 | header_size=16 u16 | total_len u32 | crc32 u32。
    由 tools/build_release.py 生成；上位机直传密文，不需要密钥。
    """
    with open(path, "rb") as f:
        raw = f.read()
    if len(raw) < 16 or raw[:4] != ENC_MAGIC:
        raise RuntimeError(f"{path}：不是 .enc 预加密升级文件（缺少 ENC1 头）")
    fmt_ver, hdr_size = struct.unpack("<HH", raw[4:8])
    total_len, crc = struct.unpack("<II", raw[8:16])
    if fmt_ver != 1 or hdr_size < 16:
        raise RuntimeError(f"{path}：.enc 头版本不支持")
    body = raw[hdr_size:]
    if len(body) != total_len:
        raise RuntimeError(f"{path}：密文长度 {len(body)} 与头声明的 {total_len} 不符")
    return body, total_len, crc


def build_frame(cmd: int, seq: int, payload: bytes = b"") -> bytes:
    body = bytes((cmd & 0xFF, seq & 0xFF)) + struct.pack("<H", len(payload)) + payload
    return SOF + body + struct.pack("<H", crc16(body))


def load_image(path: str) -> bytes:
    """读取 .bin 或 Intel HEX，返回从应用区起始（0x08002000）开始的镜像字节。"""
    if path.lower().endswith(".hex"):
        data = {}
        upper = 0
        with open(path, "r", encoding="ascii", errors="replace") as f:
            for line in f:
                line = line.strip()
                if not line:
                    continue
                if not line.startswith(":"):
                    raise ValueError("非 Intel HEX 行: " + line[:24])
                raw = bytes.fromhex(line[1:])
                if (sum(raw) & 0xFF) != 0:
                    raise ValueError("HEX 记录校验和错误: " + line[:24])
                count = raw[0]
                addr = (raw[1] << 8) | raw[2]
                rectype = raw[3]
                payload = raw[4:4 + count]
                if rectype == 0x00:
                    for i, b in enumerate(payload):
                        data[upper + addr + i] = b
                elif rectype == 0x01:
                    break
                elif rectype == 0x04:
                    upper = ((payload[0] << 8) | payload[1]) << 16
                elif rectype == 0x02:
                    upper = ((payload[0] << 8) | payload[1]) << 4
                # 其它记录类型（如 05 起始地址）忽略
        if not data:
            raise ValueError("HEX 中没有数据记录")
        lo, hi = min(data), max(data)
        if lo != APP_BASE:
            raise ValueError(
                f"HEX 基址 0x{lo:08X} 不是应用区起始 0x{APP_BASE:08X}"
                "（应用工程 IROM 必须重定位到 0x08002000）")
        out = bytearray(b"\xFF") * (hi - lo + 1)
        for a, b in data.items():
            out[a - lo] = b
        return bytes(out)

    with open(path, "rb") as f:
        return f.read()


class BootloaderLink:
    """RS485 上的 Bootloader 帧收发（一问一答，重发由本端负责）。"""

    def __init__(self, port: str, baud: int):
        self.port = serial.Serial(port, baudrate=baud, bytesize=8, parity="N",
                                  stopbits=1, timeout=0.02)
        time.sleep(0.05)
        self.port.reset_input_buffer()

    def close(self):
        self.port.close()

    def _recv_frame(self, timeout: float):
        """从接收流中取一帧，返回 (cmd, seq, payload)；超时返回 None。坏帧丢弃重同步。"""
        buf = bytearray()
        deadline = time.time() + timeout
        while True:
            chunk = self.port.read(64)
            if chunk:
                buf += chunk
            while True:
                i = buf.find(SOF)
                if i < 0:
                    if buf:
                        del buf[:-1]          # 保留最后一个字节（可能是 AA 的前半）
                    break
                if i > 0:
                    del buf[:i]
                if len(buf) < 6:
                    break
                plen = buf[4] | (buf[5] << 8)
                total = 6 + plen + 2
                if len(buf) < total:
                    break
                frame = bytes(buf[:total])
                if crc16(frame[2:6 + plen]) != struct.unpack("<H", frame[6 + plen:8 + plen])[0]:
                    del buf[:1]               # 坏帧：从下一个字节重新找同步头
                    continue
                del buf[:total]
                return frame[2], frame[3], frame[6:6 + plen]
            if time.time() >= deadline:
                return None

    def request(self, cmd: int, seq: int, payload: bytes = b"", timeout: float = 1.5):
        """发一帧并等对应应答，返回 (status, extra)；超时返回 None。"""
        self.port.reset_input_buffer()
        self.port.write(build_frame(cmd, seq, payload))
        self.port.flush()
        deadline = time.time() + timeout
        while True:
            remain = deadline - time.time()
            if remain <= 0:
                return None
            r = self._recv_frame(remain)
            if r is None:
                return None
            rcmd, rseq, rpayload = r
            if rcmd == (cmd | RSP_FLAG) and rseq == (seq & 0xFF):
                if not rpayload:
                    return 0xFF, b""
                return rpayload[0], rpayload[1:]

    def request_retry(self, cmd: int, seq: int, payload: bytes = b"", timeout: float = 1.5, attempts: int = 5):
        """带重发的请求：超时、Flash 擦写失败、回读不一致时重发同一帧。"""
        last = None
        for _ in range(attempts):
            r = self.request(cmd, seq, payload, timeout)
            if r is None:
                last = None
                continue
            st = r[0]
            if st == 0x00:
                return r
            last = r
            if st in (0x04, 0x05):
                time.sleep(0.05)
                continue
            return r
        if last is not None:
            return last
        raise RuntimeError(f"命令 0x{cmd:02X}（SEQ={seq}）无应答")


def cmd_ping(link: BootloaderLink) -> int:
    st, extra = link.request_retry(CMD_PING, 0, b"", timeout=1.0, attempts=3)
    if st != 0:
        raise RuntimeError(f"PING 失败：{STATUS_TEXT.get(st, hex(st))}")
    if len(extra) < 3:
        raise RuntimeError("PING 应答缺少附加数据")
    ver = extra[0]
    pages = extra[1] | (extra[2] << 8)
    print(f"Bootloader 已应答：协议 v{ver}，应用区 {pages} 页（{pages * PAGE_SIZE} 字节）")
    return pages


def cmd_flash(link: BootloaderLink, path: str, key: bytes, nonce: bytes):
    """path 为 .enc 时密文直传（key/nonce 不参与，工具可不含密钥）；.hex/.bin 发送时加密。"""
    if str(path).lower().endswith(".enc"):
        data, total_len, crc = load_enc(path)
        pre_encrypted = True
        print(f"镜像 {path}：{total_len} 字节（预加密，直传密文），明文 CRC32=0x{crc:08X}")
    else:
        data = load_image(path)
        total_len = len(data)
        pre_encrypted = False
        crc = zlib.crc32(data) & 0xFFFFFFFF
        print(f"镜像 {path}：{total_len} 字节，CRC32=0x{crc:08X}")
    if total_len == 0 or total_len > APP_SIZE:
        raise RuntimeError(f"镜像长度 {total_len} 超出应用区（1..{APP_SIZE}）")

    cmd_ping(link)

    def begin():
        st, _ = link.request_retry(CMD_BEGIN, 0, struct.pack("<I", total_len))
        if st != 0:
            raise RuntimeError(f"BEGIN 失败：{STATUS_TEXT.get(st, hex(st))}")

    begin()

    blocks = (total_len + BLOCK_SIZE - 1) // BLOCK_SIZE
    idx = 0
    restarts = 0
    t0 = time.time()
    while idx < blocks:
        chunk = data[idx * BLOCK_SIZE:(idx + 1) * BLOCK_SIZE]
        if not pre_encrypted:
            chunk = xor_stream(key, nonce, idx * BLOCK_SIZE, chunk)   # 明文 → 密文（协议 v3）
        st, _ = link.request_retry(CMD_DATA, idx, chunk, timeout=2.0)
        if st in (0x02, 0x03, 0x07) and restarts < 3:
            # 设备中途复位过（会话/块序号丢失）：重新 BEGIN 后从块 0 继续；
            # 已写块会被重写一遍相同内容（幂等），只是多花几秒
            restarts += 1
            print("  会话丢失，重新 BEGIN 后从块 0 继续")
            begin()
            idx = 0
            continue
        if st != 0:
            raise RuntimeError(f"块 {idx} 写入失败：{STATUS_TEXT.get(st, hex(st))}")
        idx += 1
        if idx % 64 == 0 or idx == blocks:
            print(f"  块 {idx}/{blocks}  ({time.time() - t0:.1f} s)")

    st, _ = link.request_retry(CMD_END, 0, struct.pack("<II", total_len, crc), timeout=5.0)
    if st != 0:
        raise RuntimeError(f"END 提交失败：{STATUS_TEXT.get(st, hex(st))}")
    print("升级完成，设备复位后启动新固件。")


def cmd_reboot(link: BootloaderLink):
    st, _ = link.request_retry(CMD_REBOOT, 0, b"", timeout=1.0)
    if st != 0:
        raise RuntimeError(f"REBOOT 失败：{STATUS_TEXT.get(st, hex(st))}")
    print("已请求复位。")


def main() -> int:
    parser = argparse.ArgumentParser(description="2088 Bootloader 有线升级上位机")
    parser.add_argument("--port", help="串口，如 COM5 / /dev/ttyUSB0")
    parser.add_argument("--baud", type=int, default=115200, help="默认 115200（BL_UART_BAUD）")
    parser.add_argument("--ping", action="store_true", help="只发 PING 确认设备在升级模式")
    parser.add_argument("--reboot", action="store_true", help="让设备复位（放弃升级）")
    parser.add_argument("--key", help="镜像流加密密钥，64 个十六进制字符；缺省用内置密钥")
    parser.add_argument("action", nargs="?", choices=["flash"], help="flash = 刷写固件")
    parser.add_argument("file", nargs="?", help="固件文件：.enc（预加密，可外发）或 .hex / .bin（明文）")
    args = parser.parse_args()

    if not args.port:
        parser.print_help()
        return 2
    if serial is None:
        print("需要 pyserial：pip install pyserial", file=sys.stderr)
        return 2

    key = DEFAULT_UPDATE_KEY
    if args.key:
        try:
            key = bytes.fromhex(args.key.replace(" ", ""))
        except ValueError:
            print("--key 格式错误：需要 64 个十六进制字符", file=sys.stderr)
            return 2
        if len(key) != 32:
            print("--key 需要 32 字节（64 个十六进制字符）", file=sys.stderr)
            return 2

    if args.action == "flash" and not args.file:
        print("flash 需要固件文件路径", file=sys.stderr)
        return 2
    if not (args.ping or args.reboot or args.action == "flash"):
        print("未指定动作：--ping / --reboot / flash <file>", file=sys.stderr)
        return 2

    link = BootloaderLink(args.port, args.baud)
    try:
        if args.ping:
            cmd_ping(link)
        elif args.reboot:
            cmd_reboot(link)
        elif args.action == "flash":
            cmd_flash(link, args.file, key, DEFAULT_UPDATE_NONCE)
    except (RuntimeError, ValueError, OSError) as e:
        print("失败：", e, file=sys.stderr)
        print("提示：确认设备已进入升级模式（断电，同时按住 KEY2 + KEY3 再上电），"
              "串口/波特率/RS485 接线正确。", file=sys.stderr)
        return 1
    finally:
        link.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
