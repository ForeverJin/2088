#!/usr/bin/env python3
"""生成 Tauri 应用图标源图 app-icon.png（1024x1024，纯 stdlib，无需 PIL）。

深蓝圆角方块 + 白色内框 + 三条蓝色横条（示意"升级数据块"）。
用法：python scripts/make_icon.py   （在 host/ 目录下）
"""
import math
import struct
import sys
import zlib

W = H = 1024
NAVY = (24, 64, 120, 255)
WHITE = (245, 248, 252, 255)
CLEAR = (0, 0, 0, 0)


def sdf_round_rect(x, y, x0, y0, x1, y1, r):
    px = max(x0 - x, 0, x - x1)
    py = max(y0 - y, 0, y - y1)
    return math.hypot(px, py) - r


def pixel(x, y):
    # 外层：深蓝圆角方块（四角透明）
    if sdf_round_rect(x, y, 48, 48, W - 48, H - 48, 140) > 0:
        return CLEAR
    # 内层：白色圆角块
    inner = sdf_round_rect(x, y, 236, 236, W - 236, H - 236, 96) <= 0
    if inner:
        # 三条蓝色横条
        for band in ((392, 436), (490, 534), (588, 632)):
            b0, b1 = band
            if 340 <= x < W - 340 and b0 <= y < b1:
                return NAVY
        return WHITE
    return NAVY


def main():
    rows = bytearray()
    for y in range(H):
        rows.append(0)  # filter type 0
        for x in range(W):
            rows += bytes(pixel(x, y))

    def chunk(ctype: bytes, data: bytes) -> bytes:
        c = struct.pack(">I", len(data)) + ctype + data
        c += struct.pack(">I", zlib.crc32(ctype + data) & 0xFFFFFFFF)
        return c

    ihdr = struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0)  # 8bit RGBA
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", ihdr)
           + chunk(b"IDAT", zlib.compress(bytes(rows), 9))
           + chunk(b"IEND", b""))
    out = sys.argv[1] if len(sys.argv) > 1 else "app-icon.png"
    with open(out, "wb") as f:
        f.write(png)
    print(f"written {out} ({len(png)} bytes)")


if __name__ == "__main__":
    main()
