#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ST7567 128x64 点阵屏 UI mockup 生成器。

只依赖 Pillow。每个屏幕按 128x64 的 1-bit 画布逐像素绘制，
输出 4x 放大图（最近邻）和一张总览图。
所有坐标与《UI_ST7567.md》中的版面表一致。

用法:
    python tools/ui_design/render_mockups.py
"""

import os
from PIL import Image, ImageDraw, ImageFont

W, H = 128, 64
SCALE = 4
BG = (206, 212, 184)          # STN 正显底色（偏黄绿）
FG = (26, 30, 22)             # 近黑像素
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "mockups")

# --------------------------------------------------------------------------
# 5x7 点阵字体（大字号按整数倍放大，保证与固件 5x7 字体同形）
# --------------------------------------------------------------------------
_F = {
    ' ': ["00000"] * 7,
    '!': ["00100", "00100", "00100", "00100", "00100", "00000", "00100"],
    '.': ["00000", "00000", "00000", "00000", "00000", "01100", "01100"],
    ':': ["00000", "01100", "01100", "00000", "01100", "01100", "00000"],
    '-': ["00000", "00000", "00000", "11111", "00000", "00000", "00000"],
    '/': ["00001", "00010", "00010", "00100", "01000", "01000", "10000"],
    '%': ["11000", "11001", "00010", "00100", "01000", "10011", "00011"],
    '=': ["00000", "00000", "11111", "00000", "11111", "00000", "00000"],
    '+': ["00000", "00100", "00100", "11111", "00100", "00100", "00000"],
    '?': ["01110", "10001", "00001", "00010", "00100", "00000", "00100"],
    '~': ["11000", "11000", "00000", "00000", "00000", "00000", "00000"],  # 度符号
    '0': ["01110", "10001", "10011", "10101", "11001", "10001", "01110"],
    '1': ["00100", "01100", "00100", "00100", "00100", "00100", "01110"],
    '2': ["01110", "10001", "00001", "00010", "00100", "01000", "11111"],
    '3': ["11111", "00010", "00100", "00010", "00001", "10001", "01110"],
    '4': ["00010", "00110", "01010", "10010", "11111", "00010", "00010"],
    '5': ["11111", "10000", "11110", "00001", "00001", "10001", "01110"],
    '6': ["00110", "01000", "10000", "11110", "10001", "10001", "01110"],
    '7': ["11111", "00001", "00010", "00100", "01000", "01000", "01000"],
    '8': ["01110", "10001", "10001", "01110", "10001", "10001", "01110"],
    '9': ["01110", "10001", "10001", "01111", "00001", "00010", "01100"],
    'A': ["01110", "10001", "10001", "11111", "10001", "10001", "10001"],
    'B': ["11110", "10001", "10001", "11110", "10001", "10001", "11110"],
    'C': ["01110", "10001", "10000", "10000", "10000", "10001", "01110"],
    'D': ["11110", "10001", "10001", "10001", "10001", "10001", "11110"],
    'E': ["11111", "10000", "10000", "11110", "10000", "10000", "11111"],
    'F': ["11111", "10000", "10000", "11110", "10000", "10000", "10000"],
    'G': ["01110", "10001", "10000", "10111", "10001", "10001", "01111"],
    'H': ["10001", "10001", "10001", "11111", "10001", "10001", "10001"],
    'I': ["01110", "00100", "00100", "00100", "00100", "00100", "01110"],
    'J': ["00111", "00010", "00010", "00010", "00010", "10010", "01100"],
    'K': ["10001", "10010", "10100", "11000", "10100", "10010", "10001"],
    'L': ["10000", "10000", "10000", "10000", "10000", "10000", "11111"],
    'M': ["10001", "11011", "10101", "10101", "10001", "10001", "10001"],
    'N': ["10001", "11001", "10101", "10101", "10011", "10001", "10001"],
    'O': ["01110", "10001", "10001", "10001", "10001", "10001", "01110"],
    'P': ["11110", "10001", "10001", "11110", "10000", "10000", "10000"],
    'Q': ["01110", "10001", "10001", "10001", "10101", "10010", "01101"],
    'R': ["11110", "10001", "10001", "11110", "10100", "10010", "10001"],
    'S': ["01111", "10000", "10000", "01110", "00001", "00001", "11110"],
    'T': ["11111", "00100", "00100", "00100", "00100", "00100", "00100"],
    'U': ["10001", "10001", "10001", "10001", "10001", "10001", "01110"],
    'V': ["10001", "10001", "10001", "10001", "10001", "01010", "00100"],
    'W': ["10001", "10001", "10001", "10101", "10101", "11011", "10001"],
    'X': ["10001", "01010", "00100", "00100", "00100", "01010", "10001"],
    'Y': ["10001", "01010", "00100", "00100", "00100", "00100", "00100"],
    'Z': ["11111", "00001", "00010", "00100", "01000", "10000", "11111"],
    'a': ["00000", "00000", "01110", "00001", "01111", "10001", "01111"],
    'b': ["10000", "10000", "11110", "10001", "10001", "10001", "11110"],
    'c': ["00000", "00000", "01110", "10001", "10000", "10001", "01110"],
    'f': ["00110", "01001", "01000", "11100", "01000", "01000", "01000"],
    'g': ["00000", "01111", "10001", "10001", "01111", "00001", "01110"],
    'i': ["00100", "00000", "01100", "00100", "00100", "00100", "01110"],
    'k': ["10000", "10000", "10010", "10100", "11000", "10100", "10010"],
    'm': ["00000", "00000", "11010", "10101", "10101", "10101", "10101"],
    'p': ["00000", "00000", "11110", "10001", "10001", "11110", "10000"],
    'r': ["00000", "00000", "10110", "11001", "10000", "10000", "10000"],
    's': ["00000", "00000", "01111", "10000", "01110", "00001", "11110"],
    't': ["01000", "01000", "11100", "01000", "01000", "01001", "00110"],
    'u': ["00000", "00000", "10001", "10001", "10001", "10011", "01101"],
}


class Canvas:
    def __init__(self):
        self.p = [[0] * W for _ in range(H)]

    def px(self, x, y, c=1):
        if 0 <= x < W and 0 <= y < H:
            self.p[y][x] = c

    def hline(self, x, y, w, c=1):
        for i in range(w):
            self.px(x + i, y, c)

    def vline(self, x, y, h, c=1):
        for i in range(h):
            self.px(x, y + i, c)

    def rect(self, x, y, w, h, c=1):
        self.hline(x, y, w, c)
        self.hline(x, y + h - 1, w, c)
        self.vline(x, y, h, c)
        self.vline(x + w - 1, y, h, c)

    def fill(self, x, y, w, h, c=1):
        for yy in range(y, y + h):
            for xx in range(x, x + w):
                self.px(xx, yy, c)

    def glyph(self, x, y, ch, s=1, c=1):
        if ch in _F:
            rows = _F[ch]
        elif ch.upper() in _F:
            rows = _F[ch.upper()]
        else:
            rows = _F['?']
        for ry, row in enumerate(rows):
            for rx, bit in enumerate(row):
                if bit == '1':
                    if s == 1:
                        self.px(x + rx, y + ry, c)
                    else:
                        self.fill(x + rx * s, y + ry * s, s, s, c)

    def text(self, x, y, txt, s=1, c=1):
        cx = x
        for ch in txt:
            if s == 1:
                self.glyph(cx, y, ch, 1, c)
                cx += 6
            else:
                self.glyph(cx, y, ch, s, c)
                cx += (2 * s + 2) if ch == '.' else (5 * s + 2)

    def text_right(self, right, y, txt, s=1, c=1):
        self.text(right - text_w(txt, s), y, txt, s, c)

    def text_center(self, y, txt, s=1, c=1):
        self.text((W - text_w(txt, s)) // 2, y, txt, s, c)

    def bitmap(self, x, y, rows, c=1):
        for ry, row in enumerate(rows):
            for rx, bit in enumerate(row):
                if bit == '1':
                    self.px(x + rx, y + ry, c)

    # ---- 复合元件 -------------------------------------------------------
    def status(self, left, right=None, inv=False):
        col = 0 if inv else 1
        if inv:
            self.fill(0, 0, W, 11, 1)
        else:
            self.hline(0, 11, W, 1)
        self.text(3, 2, left, 1, col)
        if right:
            self.text_right(125, 2, right, 1, col)

    def hero(self, value, unit="", top=16, scale=3):
        """大数字 + 单位，整体水平居中，单位与大数字底部对齐。"""
        nw = text_w(value, scale)
        uw = text_w(unit, 1)
        gw = nw + (4 if unit else 0) + uw
        x = (W - gw) // 2
        self.text(x, top, value, scale)
        if unit:
            self.text(x + nw + 4, top + 21 - 7, unit, 1)

    def meta(self, left, right=None, top=43):
        self.text(3, top, left)
        if right:
            self.text_right(125, top, right)

    def bar(self, permille, marker=None, x=2, y=53, w=124, h=9):
        self.rect(x, y, w, h)
        inner = w - 2
        fillw = inner * max(0, min(1000, permille)) // 1000
        if fillw:
            self.fill(x + 1, y + 1, fillw, h - 2)
        if marker is not None:
            mx = x + 1 + inner * max(0, min(1000, marker)) // 1000
            self.bitmap(mx - 2, y - 3, ["00100", "01110", "11111"])

    def footer(self, left, right):
        self.hline(0, 52, W, 1)
        self.text(3, 55, left)
        self.text_right(125, 55, right)

    def dots(self, total, done, cur, y=45):
        """6x6 进度点：已完成实心，当前空心+中心点，未做空心。"""
        gap, size = 4, 6
        total_w = total * size + (total - 1) * gap
        x = (W - total_w) // 2
        for i in range(total):
            bx = x + i * (size + gap)
            if i < done:
                self.fill(bx, y, size, size)
            else:
                self.rect(bx, y, size, size)
                if i == cur:
                    self.fill(bx + 2, y + 2, 2, 2)

    def toast(self, ok, title, code=""):
        if ok:
            tw = text_w(title, 2)
            box_w = tw + 8 + 8 + 12
            icon = ICON_CHECK
        else:
            tw = max(text_w(title, 1), text_w(code, 1))
            box_w = tw + 8 + 8 + 12
            icon = ICON_CROSS
        box_h = 24
        x = (W - box_w) // 2
        y = 20
        self.fill(x, y, box_w, box_h)
        self.bitmap(x + 6, y + 8, icon, 0)
        if ok:
            self.text(x + 20, y + 5, title, 2, 0)
        else:
            self.text(x + 20, y + 3, title, 1, 0)
            self.text(x + 20, y + 13, code, 1, 0)


def text_w(txt, s=1):
    if s == 1:
        return 6 * len(txt) - 1 if txt else 0
    w = 0
    for ch in txt:
        w += (2 * s + 2) if ch == '.' else (5 * s + 2)
    return w - 2


ICON_CHECK = [
    "........",
    ".......#",
    "......##",
    ".....##.",
    "##..##..",
    ".####...",
    "..##....",
    "........",
]
ICON_CROSS = [
    "##....##",
    ".##..##.",
    "..####..",
    "...##...",
    "..####..",
    ".##..##.",
    "##....##",
    "........",
]
ICON_TREND_UP = [
    "...#...",
    "..###..",
    ".#####.",
    "...#...",
    "...#...",
    "...#...",
    "...#...",
]
ICON_TREND_DOWN = [
    "...#...",
    "...#...",
    "...#...",
    "...#...",
    ".#####.",
    "..###..",
    "...#...",
]
ICON_TREND_FLAT = [
    ".......",
    ".......",
    "..###..",
    ".......",
    "..###..",
    ".......",
    ".......",
]
ICON_SCROLL_UP = ["..#..", ".###.", "#####"]
ICON_SCROLL_DOWN = ["#####", ".###.", "..#.."]


# --------------------------------------------------------------------------
# 各屏幕
# --------------------------------------------------------------------------
def scr_boot():
    c = Canvas()
    c.text_center(12, "2088", 3)
    c.text_center(38, "PRESSURE SWITCH", 1)
    c.text_right(125, 56, "V1.00", 1)
    c.rect(2, 54, 94, 5)
    c.fill(3, 55, 60, 3)
    return c


def scr_normal(value, unit, mode, temp, hi, scale, marker, trend):
    c = Canvas()
    c.status(mode)
    c.bitmap(3 + text_w(mode) + 5, 2, trend)
    c.hero(value, unit)
    c.meta("T " + temp, hi)
    c.bar(scale, marker)
    return c


def scr_alarm(value, unit, mode, temp, hi, scale, marker, trend, code, can_reset):
    c = Canvas()
    c.status("! " + code, inv=True)
    c.bitmap(3 + text_w("! " + code) + 5, 2, trend, 0)
    c.hero(value, unit)
    c.meta("T " + temp, "SET=RESET" if can_reset else hi)
    c.bar(scale, marker)
    return c


def scr_invalid(temp, right_hint, status_text):
    c = Canvas()
    c.status(status_text)
    c.hero("----", "MPa")
    c.meta("T " + temp, right_hint)
    c.bar(0)
    return c


def scr_select(number, name, value, unit):
    c = Canvas()
    c.status("MENU")
    c.text_center(12, "P" + number, 3)
    c.text_center(35, name)
    uw = text_w(unit)
    vw = text_w(value)
    total = vw + (4 if unit else 0) + uw
    x = (W - total) // 2
    c.text(x, 43, value)
    if unit:
        c.text(x + vw + 4, 43, unit)
    c.bitmap(119, 16, ICON_SCROLL_UP)
    c.bitmap(119, 28, ICON_SCROLL_DOWN)
    c.footer("SET=EDIT", "HOLD=EXIT")
    return c


def scr_edit(number, name, value, unit, vmin, vmax, frac):
    c = Canvas()
    c.status("EDIT", "P" + number)
    c.text_center(12, name)
    c.hero(value, unit, top=21)
    # 量程标尺：左端 min，右端 max，中间按当前值填充
    c.text(3, 44, vmin)
    c.text_right(125, 44, vmax)
    x0, x1 = 3 + text_w(vmin) + 3, 125 - text_w(vmax) - 3
    bw = x1 - x0
    c.rect(x0, 46, bw, 5)
    fw = (bw - 2) * max(0, min(1000, frac)) // 1000
    if fw:
        c.fill(x0 + 1, 47, fw, 3)
    c.footer("SET=SAVE", "HOLD=ESC")
    return c


def scr_edit_enum(number, name, option, opts, active):
    c = Canvas()
    c.status("EDIT", "P" + number)
    c.text_center(12, name)
    c.text_center(20, option, 3)
    # 选项条：0/1 两个胶囊，激活项反显
    widths = [text_w(o) + 8 for o in opts]
    total = sum(widths) + 4
    x = (W - total) // 2
    for i, o in enumerate(opts):
        if i == active:
            c.fill(x, 43, widths[i], 9)
            c.text(x + 4, 44, o, 1, 0)
        else:
            c.rect(x, 43, widths[i], 9)
            c.text(x + 4, 44, o, 1, 1)
        x += widths[i] + 4
    c.footer("SET=SAVE", "HOLD=ESC")
    return c


def scr_feedback(ok, title, code):
    c = scr_select("05", "OVERLOAD HI", "12.50", "MPa")
    c.toast(ok, title, code)
    return c


def scr_count(tag, num, label, big, rng):
    c = Canvas()
    c.status(tag, "P" + num)
    c.text_center(12, label)
    c.text_center(21, big, 3)
    c.text_center(44, rng)
    c.footer("SET=NEXT", "HOLD=EXIT")
    return c


def scr_fit_point(idx, total, value, unit, done, sampling=False):
    c = Canvas()
    c.status("FIT CAL", "%d/%d" % (idx, total))
    c.text_center(12, "APPLY PRESSURE")
    c.hero(value, unit, top=21)
    c.dots(total, done, idx - 1, y=45)
    if sampling:
        c.footer("SAMPLING...", "HOLD=EXIT")
    else:
        c.footer("SET=SAMPLE", "HOLD=EXIT")
    return c


def scr_tcomp_temp(ti, total, temp, done, waiting=False):
    c = Canvas()
    c.status("T-COMP", "T%d/%d" % (ti, total))
    c.text_center(12, "STABILIZE TEMP")
    c.hero(temp, "~C", top=21)
    c.dots(total, done, ti - 1, y=45)
    if waiting:
        c.footer("WAITING...", "HOLD=EXIT")
    else:
        c.footer("SET=CAPTURE", "HOLD=EXIT")
    return c


def scr_tcomp_point(ti, ttotal, pi, ptotal, value, unit, filled, cells, waiting=False):
    c = Canvas()
    c.status("T-COMP", "T%d P%d/%d" % (ti, pi, ptotal))
    c.text_center(12, "APPLY PRESSURE")
    c.hero(value, unit, top=21)
    # 网格进度条 + 已采格数
    c.rect(4, 45, 94, 5)
    fw = 92 * filled // max(1, cells)
    if fw:
        c.fill(5, 46, fw, 3)
    c.text(102, 44, "%d/%d" % (filled, cells))
    if waiting:
        c.footer("SAMPLING...", "HOLD=EXIT")
    else:
        c.footer("SET=SAMPLE", "HOLD=EXIT")
    return c


# --------------------------------------------------------------------------
# 输出
# --------------------------------------------------------------------------
def to_image(c):
    img = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(img)
    for y in range(H):
        for x in range(W):
            if c.p[y][x]:
                d.point((x, y), fill=FG)
    return img.resize((W * SCALE, H * SCALE), Image.NEAREST)


def save(c, name, sheet, label, font):
    img = to_image(c)
    path = os.path.join(OUT, name + ".png")
    img.save(path)
    sheet.append((img, label))
    return path


def main():
    os.makedirs(OUT, exist_ok=True)
    try:
        font = ImageFont.truetype("C:/Windows/Fonts/msyh.ttc", 20)
    except Exception:
        font = ImageFont.load_default()

    screens = []

    def add(c, name, label):
        save(c, name, screens, label, font)

    add(scr_boot(), "00_boot", "开机画面")
    add(scr_normal("8.42", "MPa", "PRESSURE", "26.4~C", "HI 12.00",
                   560, 800, ICON_TREND_UP), "01_normal_pressure", "正常测量 - 压力")
    add(scr_normal("12.34", "t", "LOAD", "26.4~C", "HI 12.00",
                   560, 800, ICON_TREND_FLAT), "02_normal_weight", "正常测量 - 重量")
    add(scr_alarm("12.86", "MPa", "PRESSURE", "26.4~C", "HI 12.00",
                  700, 800, ICON_TREND_UP, "E.3 OVERLOAD", True),
        "03_alarm_e3", "报警 E.3（可手动复位）")
    add(scr_alarm("21.50", "MPa", "PRESSURE", "26.4~C", "HI 12.00",
                  900, 800, ICON_TREND_UP, "E.5 LIMIT", True),
        "04_alarm_e5", "报警 E.5 极限压力")
    add(scr_invalid("26.4~C", "P97 CAL", "NOT CAL"),
        "05_invalid_cal", "未标定 / 采样无效")
    add(scr_select("05", "OVERLOAD HI", "12.50", "MPa"),
        "06_menu_select", "菜单 - 选择参数号")
    add(scr_edit("05", "OVERLOAD HI", "12.50", "MPa", "0.00", "99.99", 125),
        "07_menu_edit", "菜单 - 数值编辑")
    add(scr_edit_enum("09", "DISPLAY MODE", "LOAD", ["0 PRESS", "1 LOAD"], 1),
        "08_menu_edit_enum", "菜单 - 枚举编辑（P09）")
    add(scr_feedback(True, "SAVED", ""),
        "09_toast_saved", "保存成功提示")
    add(scr_feedback(False, "E-4", "FIT FAIL"),
        "10_toast_error", "失败提示")
    add(scr_count("FIT CAL", "97", "PRESSURE POINTS", "5", "3 - 8"),
        "11_fit_count", "P97 拟合标定 - 选点数")
    add(scr_fit_point(2, 5, "12.50", "MPa", 1),
        "12_fit_point", "P97 拟合标定 - 第 2 点")
    add(scr_fit_point(2, 5, "12.50", "MPa", 1, sampling=True),
        "13_fit_sampling", "P97 拟合标定 - 采样等待")
    add(scr_tcomp_temp(1, 3, "24.6", 0),
        "14_tcomp_temp", "P96 温度补偿 - 温度点")
    add(scr_tcomp_temp(1, 3, "24.6", 0, waiting=True),
        "15_tcomp_temp_wait", "P96 温度补偿 - 等待稳定")
    add(scr_tcomp_point(1, 3, 2, 5, "12.50", "MPa", 6, 15),
        "16_tcomp_point", "P96 温度补偿 - 压力点")

    # 总览图
    cols = 3
    tw, th = W * SCALE, H * SCALE
    pad, label_h = 18, 30
    rows = (len(screens) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * (tw + pad) + pad,
                              rows * (th + label_h + pad) + pad), (245, 246, 242))
    d = ImageDraw.Draw(sheet)
    for i, (img, label) in enumerate(screens):
        r, col = divmod(i, cols)
        x = pad + col * (tw + pad)
        y = pad + r * (th + label_h + pad)
        d.rectangle([x - 2, y - 2, x + tw + 1, y + th + 1], fill=(40, 44, 36))
        sheet.paste(img, (x, y))
        d.text((x, y + th + 4), label, font=font, fill=(30, 32, 28))
    sheet.save(os.path.join(OUT, "contact_sheet.png"))
    print("wrote %d screens to %s" % (len(screens), OUT))


if __name__ == "__main__":
    main()
