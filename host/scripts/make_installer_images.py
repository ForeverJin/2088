#!/usr/bin/env python3
"""生成 NSIS 安装/卸载界面品牌位图（24-bit BMP）。

复用 make_icon.py 的 SDF 几何，保证安装界面里的芯片与软件图标完全同源：
- src-tauri/installer/sidebar.bmp：欢迎页/完成页左侧竖图，原生控件尺寸 164x314
- src-tauri/installer/header.bmp：内页右上角横幅，原生控件尺寸 150x57（白底，与 MUI2 页眉底色融合）

依赖 Pillow（仅用于文字排版与高质量缩放）：
    py -3 scripts/make_installer_images.py          # 在 host/ 下执行
"""
import math
import os
import sys

from PIL import Image, ImageDraw, ImageFont

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import make_icon as mi  # noqa: E402

HOST_DIR = os.path.dirname(SCRIPT_DIR)
OUT_DIR = os.path.join(HOST_DIR, "src-tauri", "installer")

FONT_BOLD = r"C:\Windows\Fonts\msyhbd.ttc"
FONT_REG = r"C:\Windows\Fonts\msyh.ttc"
FONT_EN = r"C:\Windows\Fonts\segoeui.ttf"

SS = 4  # 超采样倍数，缩小后边缘与文字更平滑


def font(path: str, size_px: float):
    return ImageFont.truetype(path, max(1, round(size_px * SS)))


def draw_tracked_centered(draw: ImageDraw.ImageDraw, cx: float, cy: float, text: str, fnt, fill, tracking: float = 0.0):
    """以墨迹中心 (cx, cy)（单位：最终像素）居中绘制，可加字距，消除字体 ascender 留白造成的偏移。"""
    ws = [draw.textlength(ch, font=fnt) for ch in text]
    total_w = sum(ws) + tracking * SS * max(0, len(text) - 1)
    x0, y0, x1, y1 = fnt.getbbox(text)
    ink_h = y1 - y0
    x = cx * SS - total_w / 2.0 - x0
    y = cy * SS - ink_h / 2.0 - y0
    for ch, w in zip(text, ws):
        draw.text((x, y), ch, font=fnt, fill=fill)
        x += w + tracking * SS


def emblem_tile_rgba(size_px: int) -> Image.Image:
    """完整图标方块（蓝渐变圆角底 + 白芯片 + 深蓝箭头），连续坐标 SDF 抗锯齿。"""
    n = size_px * SS
    u = n / 1024.0
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    px = img.load()
    for y in range(n):
        fy = (y + 0.5) / u
        for x in range(n):
            fx = (x + 0.5) / u
            dt = mi.sd_round_box(fx - 512.0, fy - 512.0, 440.0, 440.0, 206.0)
            cov_t = mi.clamp01(0.5 - dt * u)
            if cov_t <= 0.0:
                continue
            col = mi.tile_color(fx, fy)
            col = mi.over(col, mi.C_WHITE, mi.clamp01(0.5 - mi.chip_white_sdf(fx, fy) * u))
            col = mi.over(col, mi.C_NAVY, mi.clamp01(0.5 - mi.arrow_sdf(fx, fy) * u))
            px[x, y] = (int(round(col[0])), int(round(col[1])), int(round(col[2])), int(round(cov_t * 255)))
    return img


def chip_only_rgba(size_px: int) -> Image.Image:
    """无外底色的白色芯片 + 深蓝箭头（箭头位于芯片本体内部，整体覆盖度即芯片覆盖度）。"""
    n = size_px * SS
    u = n / 1024.0
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    px = img.load()
    for y in range(n):
        fy = (y + 0.5) / u
        for x in range(n):
            fx = (x + 0.5) / u
            dc = mi.chip_white_sdf(fx, fy)
            cw = mi.clamp01(0.5 - dc * u)
            if cw <= 0.0:
                continue
            col = mi.over(mi.C_WHITE, mi.C_NAVY, mi.clamp01(0.5 - mi.arrow_sdf(fx, fy) * u))
            px[x, y] = (int(round(col[0])), int(round(col[1])), int(round(col[2])), int(round(cw * 255)))
    return img


def make_sidebar():
    w, h = 164, 314
    n_w, n_h = w * SS, h * SS
    # 纵向品牌渐变：#3487f5 -> #1f63d6 -> #184078
    top_c, mid_c, bot_c = (0x34, 0x87, 0xF5), (0x1F, 0x63, 0xD6), (0x18, 0x40, 0x78)
    img = Image.new("RGBA", (n_w, n_h), (0, 0, 0, 255))
    px = img.load()
    for y in range(n_h):
        t = y / max(1, n_h - 1)
        col = mi.mix_rgb(top_c, mid_c, t / 0.42) if t < 0.42 else mi.mix_rgb(mid_c, bot_c, (t - 0.42) / 0.58)
        col = mi.over(col, mi.C_WHITE, 0.10 * (1.0 - mi.clamp01(t / 0.35)))
        row_col = (int(round(col[0])), int(round(col[1])), int(round(col[2])), 255)
        for x in range(n_w):
            px[x, y] = row_col

    # 低对比度 PCB 走线纹理（布置在边角，避开文字阅读区）
    overlay = Image.new("RGBA", (n_w, n_h), (0, 0, 0, 0))
    od = ImageDraw.Draw(overlay)
    trace_col = (255, 255, 255, 20)
    via_col = (255, 255, 255, 30)
    traces = [
        [(w, 18), (w - 22, 40), (w - 22, 62), (w - 32, 72)],
        [(w, 30), (w - 14, 44), (w - 14, 82), (w - 26, 94)],
        [(0, 238), (18, 256), (18, 286), (30, 298)],
        [(0, 250), (10, 260), (10, 292), (20, 302)],
        [(w, 266), (w - 16, 282), (w - 16, 314)],
        [(0, 24), (16, 40), (16, 58)],
    ]
    for pts in traces:
        sp = [(a * SS, b * SS) for a, b in pts]
        od.line(sp, fill=trace_col, width=round(1.4 * SS), joint="curve")
        ex, ey = sp[-1]
        r = 2.2 * SS
        od.ellipse([ex - r, ey - r, ex + r, ey + r], outline=via_col, width=SS)
    img = Image.alpha_composite(img, overlay)

    # 芯片背后柔和光晕
    glow = Image.new("RGBA", (n_w, n_h), (0, 0, 0, 0))
    gpx = glow.load()
    gcx, gcy, gr = 82.0 * SS, 104.0 * SS, 58.0 * SS
    for y in range(max(0, int(gcy - gr)), min(n_h, int(gcy + gr))):
        for x in range(max(0, int(gcx - gr)), min(n_w, int(gcx + gr))):
            d = math.hypot(x - gcx, y - gcy) / gr
            if d < 1.0:
                a = (1.0 - d) ** 2 * 0.22
                gpx[x, y] = (255, 255, 255, int(round(a * 255)))
    img = Image.alpha_composite(img, glow)

    chip = chip_only_rgba(148)
    img.alpha_composite(chip, (round(82 * SS - chip.width / 2), round(104 * SS - chip.height / 2)))

    draw = ImageDraw.Draw(img)
    draw_tracked_centered(draw, 82, 181, "2088Host", font(FONT_BOLD, 20), (255, 255, 255, 255), tracking=0.4)
    draw_tracked_centered(draw, 82, 212, "固件升级", font(FONT_BOLD, 14), (232, 242, 255, 255), tracking=3.0)

    bar_w, bar_h = 26, 3
    bx0 = (82 - bar_w / 2) * SS
    by0 = (235 - bar_h / 2) * SS
    draw.rounded_rectangle([bx0, by0, bx0 + bar_w * SS, by0 + bar_h * SS], radius=1.5 * SS, fill=(126, 182, 255, 230))

    draw_tracked_centered(draw, 82, 285, "FIRMWARE UPDATE", font(FONT_EN, 8.5), (169, 206, 255, 255), tracking=1.2)

    out = img.convert("RGB").resize((w, h), Image.Resampling.LANCZOS)
    os.makedirs(OUT_DIR, exist_ok=True)
    path = os.path.join(OUT_DIR, "sidebar.bmp")
    out.save(path, "BMP")
    print("written", path)


def make_header():
    w, h = 150, 57
    img = Image.new("RGBA", (w * SS, h * SS), (255, 255, 255, 255))
    draw = ImageDraw.Draw(img)

    f_name = font(FONT_BOLD, 12.5)
    f_sub = font(FONT_REG, 9.5)
    name_txt, sub_txt = "2088Host", "固件升级"
    text_w = max(draw.textlength(name_txt, font=f_name), draw.textlength(sub_txt, font=f_sub)) / SS

    tile_sz, gap = 34, 8
    group_w = tile_sz + gap + text_w
    gx = (w - group_w) / 2.0
    gy = (h - tile_sz) / 2.0

    tile = emblem_tile_rgba(tile_sz)
    img.alpha_composite(tile, (round(gx * SS), round(gy * SS)))

    draw_tracked_centered(draw, gx + tile_sz + gap + text_w / 2.0, gy + 11.0, name_txt, f_name, (0x18, 0x40, 0x78, 255))
    draw_tracked_centered(draw, gx + tile_sz + gap + text_w / 2.0, gy + 26.5, sub_txt, f_sub, (0x5B, 0x6B, 0x85, 255), tracking=0.6)

    out = img.convert("RGB").resize((w, h), Image.Resampling.LANCZOS)
    os.makedirs(OUT_DIR, exist_ok=True)
    path = os.path.join(OUT_DIR, "header.bmp")
    out.save(path, "BMP")
    print("written", path)


if __name__ == "__main__":
    make_sidebar()
    make_header()
