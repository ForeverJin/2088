#!/usr/bin/env python3
"""2088 Bootloader 有线升级上位机（自定义帧协议，帧格式与命令见 Bootloader/Include/bl_proto.h）。

用法示例：
    python tools/bl_flash.py --port COM5 --ping
    python tools/bl_flash.py --port COM5 flash App/MDK/Objects/2088.hex
    python tools/bl_flash.py --port COM5 --reboot

进入升级模式：断电，同时按住 KEY2 + KEY3 再上电（--ping 应有应答）；
应用区无有效镜像时上电也会自动停在升级模式。
默认 115200 8N1（与 Bootloader/Include/bl_uart.h 的 BL_UART_BAUD 一致）。
支持 .hex（Intel HEX，基址必须是 0x08002000）和 .bin（从应用区起始算，长度不超过 APP_SIZE）。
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
APP_BASE = 0x08002000
APP_SIZE = 0xDC00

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


def cmd_flash(link: BootloaderLink, path: str):
    data = load_image(path)
    if len(data) == 0 or len(data) > APP_SIZE:
        raise RuntimeError(f"镜像长度 {len(data)} 超出应用区（1..{APP_SIZE}）")
    crc = zlib.crc32(data) & 0xFFFFFFFF
    print(f"镜像 {path}：{len(data)} 字节，CRC32=0x{crc:08X}")

    cmd_ping(link)

    def begin():
        st, _ = link.request_retry(CMD_BEGIN, 0, struct.pack("<I", len(data)))
        if st != 0:
            raise RuntimeError(f"BEGIN 失败：{STATUS_TEXT.get(st, hex(st))}")

    begin()

    pages = (len(data) + PAGE_SIZE - 1) // PAGE_SIZE
    t0 = time.time()
    for idx in range(pages):
        chunk = data[idx * PAGE_SIZE:(idx + 1) * PAGE_SIZE]
        st, _ = link.request_retry(CMD_DATA, idx, chunk, timeout=2.0)
        if st == 0x07:
            # 会话丢失（设备中途复位过）：已写入的页还在 Flash 里，重新 BEGIN 后重试本页即可
            print("  会话丢失，重新 BEGIN 后重试本页")
            begin()
            st, _ = link.request_retry(CMD_DATA, idx, chunk, timeout=2.0)
        if st != 0:
            raise RuntimeError(f"第 {idx} 页写入失败：{STATUS_TEXT.get(st, hex(st))}")
        if (idx + 1) % 10 == 0 or idx + 1 == pages:
            print(f"  页 {idx + 1}/{pages}  ({time.time() - t0:.1f} s)")

    st, _ = link.request_retry(CMD_END, 0, struct.pack("<II", len(data), crc), timeout=5.0)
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
    parser.add_argument("action", nargs="?", choices=["flash"], help="flash = 刷写固件")
    parser.add_argument("file", nargs="?", help="固件文件 .hex 或 .bin")
    args = parser.parse_args()

    if not args.port:
        parser.print_help()
        return 2
    if serial is None:
        print("需要 pyserial：pip install pyserial", file=sys.stderr)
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
            cmd_flash(link, args.file)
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
