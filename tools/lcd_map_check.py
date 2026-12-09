#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LCM59020 段码表校验：把 display_lcm59020.c 的映射表与排布说明第 6 节逐格对比。

用法（在工程根或任意目录均可）：
    python -I tools/lcd_map_check.py
    python -I tools/lcd_map_check.py <排布说明.md> <display_lcm59020.c>

映射口径（2026-12-07 显示板 2088GTTRS485-1 修订，U4 = HT1620）：
  排布说明里的 SEG 是 LCD 自己的标号，不能直接当芯片 SEG；
  原理图接线为：
    芯片 SEG0~SEG27 -> U2 PIN5~PIN32（玻璃 SEG1~SEG28）
    芯片 SEG28~SEG31 -> 悬空
  所以按文档 PIN 号换算：glass = PIN - 4；chip = glass - 1（即 PIN - 5）。
  PIN1~PIN4 是 COM，不参与。
  上一版（2026-12-04）接线是芯片 SEG9 悬空、SEG10 起与玻璃同名直连，
  本版已修正为全段连续。

检查内容：
  1. s_symbol_map 的 55 个符号（X1~X21、S1~S34）；
  2. s_digit_map 的 8 位数码管 × 7 段（D1~D8，A~G）。
  共 111 个显示单元。任一格不一致则返回 1。修改段表或排布说明后跑一遍，避免手抄错位。
"""

import os
import re
import sys

# Windows 控制台默认 GBK，统一按 UTF-8 输出，避免中文提示乱码
try:
    sys.stdout.reconfigure(encoding="utf-8")
except AttributeError:
    pass

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_DOC = os.path.join(ROOT, os.pardir, "DOC", "LCM59020_段码排布说明.md")
DEFAULT_C = os.path.join(ROOT, "App", "Source", "display_lcm59020.c")

DIGIT_COUNT = 8


def cells(line):
    """拆分 markdown 表格行，去掉首尾竖线和加粗标记。"""
    return [x.strip().strip("*").strip() for x in line.strip().strip("|").split("|")]


def parse_doc(path):
    """返回 {符号名: (PIN, COM)}；数码管段名如 1A~8G，图标名如 S1、X1。

    注意：文档里的 SEG 号是 LCD 自己的标号，和芯片引脚对不上；软件只按
    原理图接线（见 to_chip）用 PIN 号建表，所以这里保留 PIN 而不是 SEG。
    """
    lines = open(path, encoding="utf-8").read().splitlines()
    mapping = {}

    for i, line in enumerate(lines):
        if not line.startswith("| **段极**"):
            continue

        pins = [int(x) for x in cells(lines[i - 2])[1:]]
        com_rows = [cells(lines[i + 1 + k])[1:] for k in range(4)]

        for j, pin in enumerate(pins):
            for com in range(4):
                value = com_rows[com][j]
                if value == "—" or value.startswith("COM"):
                    continue
                if value in mapping:
                    raise ValueError("排布说明出现重复符号：%s" % value)
                mapping[value] = (pin, com)

    if not mapping:
        raise ValueError("没有在排布说明中找到段码表（表头应为 | **段极** |）")
    return mapping


def parse_c_table(text, name):
    """提取 C 数组里按顺序出现的所有 LCD_BIT(seg, com)。"""
    match = re.search(name + r"(?:\[[^\]]*\])+\s*=\s*\{(.*?)\n\};", text, re.S)
    if not match:
        raise ValueError("在 display_lcm59020.c 中找不到数组 %s" % name)
    return [(int(a), int(b)) for a, b in
            re.findall(r"LCD_BIT\(\s*(\d+)\s*,\s*(\d+)\s*\)", match.group(1))]


def to_chip(cell):
    """LCD 文档 (PIN, COM) -> HT1620 芯片 SEG（按 2088GTTRS485-1 2026-12-07 接线）。"""
    if cell is None:
        return None
    pin, com = cell
    if pin < 5:
        return None                     # PIN1~4 = COM1~COM4
    glass = pin - 4                     # 玻璃 SEG1~SEG28（1 基）
    chip = glass - 1                    # 芯片 SEG0~SEG27 连续对应玻璃 SEG1~28
    return (chip, com)


def main():
    doc_path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_DOC
    c_path = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_C

    doc_map = parse_doc(doc_path)
    c_text = open(c_path, encoding="utf-8").read()

    # 符号表：顺序必须与 lcm59020_symbol_t 一致
    symbol_order = ["X%d" % n for n in range(1, 22)] + \
                   ["S%d" % n for n in range(1, 35)]
    c_symbols = parse_c_table(c_text, "s_symbol_map")
    if len(c_symbols) != len(symbol_order):
        print("符号表长度不符：C=%d，期望=%d" % (len(c_symbols), len(symbol_order)))
        return 1

    errors = []
    for name, got in zip(symbol_order, c_symbols):
        want = to_chip(doc_map.get(name))
        if want != got:
            errors.append("符号 %-4s C=%s 文档(换算后)=%s" % (name, got, want))

    # 数码管：D1~D8 × A~G，顺序为行优先
    segment_letters = "ABCDEFG"
    c_digits = parse_c_table(c_text, "s_digit_map")
    if len(c_digits) != DIGIT_COUNT * 7:
        print("数码管表长度不符：C=%d，期望=%d" % (len(c_digits), DIGIT_COUNT * 7))
        return 1

    for digit in range(DIGIT_COUNT):
        for seg_idx in range(7):
            name = "%d%s" % (digit + 1, segment_letters[seg_idx])
            got = c_digits[digit * 7 + seg_idx]
            want = to_chip(doc_map.get(name))
            if want != got:
                errors.append("数码管 %-4s C=%s 文档(换算后)=%s" % (name, got, want))

    total_symbols = sum(1 for key in doc_map if key[0] in "SX")
    total_digits = sum(1 for key in doc_map if re.fullmatch(r"[1-8][A-G]", key))
    print("排布说明：%d 个显示单元（符号 %d + 数码管段 %d）"
          % (len(doc_map), total_symbols, total_digits))
    print("C 映射表：符号 %d + 数码管段 %d" % (len(c_symbols), len(c_digits)))

    if errors:
        print("发现 %d 处不一致：" % len(errors))
        for item in errors:
            print("  " + item)
        return 1

    print("全部一致")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (IOError, OSError, ValueError) as exc:
        print("ERROR: %s" % exc, file=sys.stderr)
        sys.exit(2)
