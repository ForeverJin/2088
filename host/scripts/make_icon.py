#!/usr/bin/env python3
"""生成 Tauri 应用图标源图 app-icon.png（1024x1024，纯 stdlib SDF 抗锯齿绘制，无需 PIL）。

设计（芯片写入）：蓝渐变圆角底 + 白色芯片引脚轮廓 + 深蓝上升箭头，呼应“给设备固件升级”。
用法：
    python scripts/make_icon.py            # 在 host/ 目录下生成 app-icon.png
    npx tauri icon app-icon.png            # 重新生成 src-tauri/icons/ 下全套尺寸与 icon.ico/icon.icns
"""
import math
import struct
import sys
import zlib

W = H = 1024
TILE_LO, TILE_HI = 70, 954  # 仅在这块包围盒内做 SDF 计算，其余全透明


def clamp01(v: float) -> float:
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else v)


def sd_round_box(px: float, py: float, hx: float, hy: float, r: float) -> float:
    qx = abs(px) - hx + r
    qy = abs(py) - hy + r
    ax, ay = max(qx, 0.0), max(qy, 0.0)
    return math.hypot(ax, ay) + min(max(qx, qy), 0.0) - r


def sd_triangle(px, py, ax, ay, bx, by, cx, cy) -> float:
    e0x, e0y = bx - ax, by - ay
    e1x, e1y = cx - bx, cy - by
    e2x, e2y = ax - cx, ay - cy
    v0x, v0y = px - ax, py - ay
    v1x, v1y = px - bx, py - by
    v2x, v2y = px - cx, py - cy
    d0 = clamp01((v0x * e0x + v0y * e0y) / (e0x * e0x + e0y * e0y))
    d1 = clamp01((v1x * e1x + v1y * e1y) / (e1x * e1x + e1y * e1y))
    d2 = clamp01((v2x * e2x + v2y * e2y) / (e2x * e2x + e2y * e2y))
    q0x, q0y = v0x - e0x * d0, v0y - e0y * d0
    q1x, q1y = v1x - e1x * d1, v1y - e1y * d1
    q2x, q2y = v2x - e2x * d2, v2y - e2y * d2
    s = 1.0 if (e0x * e2y - e0y * e2x) >= 0 else -1.0
    p0 = (q0x * q0x + q0y * q0y, s * (v0x * e0y - v0y * e0x))
    p1 = (q1x * q1x + q1y * q1y, s * (v1x * e1y - v1y * e1x))
    p2 = (q2x * q2x + q2y * q2y, s * (v2x * e2y - v2y * e2x))
    best = min(p0, p1, p2)
    return -math.sqrt(best[0]) * (1.0 if best[1] >= 0 else -1.0)


def mix_rgb(c1, c2, t: float):
    return (c1[0] + (c2[0] - c1[0]) * t, c1[1] + (c2[1] - c1[1]) * t, c1[2] + (c2[2] - c1[2]) * t)


def over(dst, src, alpha: float):
    if alpha <= 0.0:
        return dst
    return mix_rgb(dst, src, alpha)


# 与 SVG 版一致的渐变（objectBoundingBox 换算到像素坐标：方块范围 72..952）
G_P1 = (72 + 0.1 * 880, 72 + 0.0 * 880)
G_P2 = (72 + 0.85 * 880, 72 + 1.0 * 880)
_GDX, _GDY = G_P2[0] - G_P1[0], G_P2[1] - G_P1[1]
_GLEN2 = _GDX * _GDX + _GDY * _GDY
C_A0, C_A1, C_A2 = (0x34, 0x87, 0xF5), (0x1F, 0x63, 0xD6), (0x18, 0x40, 0x78)
C_NAVY = (0x18, 0x40, 0x78)
C_WHITE = (255, 255, 255)


def tile_color(x: float, y: float):
    t = clamp01(((x - G_P1[0]) * _GDX + (y - G_P1[1]) * _GDY) / _GLEN2)
    col = mix_rgb(C_A0, C_A1, t * 2.0) if t < 0.5 else mix_rgb(C_A1, C_A2, (t - 0.5) * 2.0)
    gloss_t = clamp01((y - 72.0) / 440.0)
    return over(col, C_WHITE, 0.15 * (1.0 - gloss_t))


# 12 个引脚（SDF 圆角矩形参数：中心 x/y + 半宽/半高 + 圆角）
PINS = []
for pos in (356, 486, 616):
    c = pos + 26
    PINS.append((c, 240.0, 26.0, 44.0, 26.0))
    PINS.append((c, 784.0, 26.0, 44.0, 26.0))
    PINS.append((240.0, c, 44.0, 26.0, 26.0))
    PINS.append((784.0, c, 44.0, 26.0, 26.0))


def chip_white_sdf(x: float, y: float) -> float:
    d = sd_round_box(x - 512.0, y - 512.0, 228.0, 228.0, 104.0)
    if 195.0 <= x <= 829.0 and 195.0 <= y <= 829.0:
        for px, py, hx, hy, r in PINS:
            dp = sd_round_box(x - px, y - py, hx, hy, r)
            if dp < d:
                d = dp
    return d


def arrow_sdf(x: float, y: float) -> float:
    dt = sd_triangle(x, y, 512.0, 366.0, 654.0, 506.0, 370.0, 506.0) - 14.0
    ds = sd_round_box(x - 512.0, y - 568.0, 48.0, 88.0, 20.0)
    return min(dt, ds)


def pixel(x: int, y: int):
    fx, fy = x + 0.5, y + 0.5
    dt = sd_round_box(fx - 512.0, fy - 512.0, 440.0, 440.0, 206.0)
    cov_t = clamp01(0.5 - dt)
    if cov_t <= 0.0:
        return 0, 0, 0, 0
    col = tile_color(fx, fy)
    col = over(col, C_WHITE, clamp01(0.5 - chip_white_sdf(fx, fy)))
    col = over(col, C_NAVY, clamp01(0.5 - arrow_sdf(fx, fy)))
    return int(round(col[0])), int(round(col[1])), int(round(col[2])), int(round(cov_t * 255))


def main():
    rows = bytearray()
    for y in range(H):
        rows.append(0)  # filter type 0
        if y < TILE_LO or y >= TILE_HI:
            rows += b"\x00\x00\x00\x00" * W
            continue
        for x in range(W):
            if x < TILE_LO or x >= TILE_HI:
                rows += b"\x00\x00\x00\x00"
            else:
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
