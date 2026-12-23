#!/usr/bin/env python3
"""2088 一键编译发布脚本。

用法：
    python tools/build_release.py                 # 全量重编译 BL + 应用，输出到 release/<name>/
    python tools/build_release.py --skip-build    # 不重新编译，直接从现有 Objects 收集
    python tools/build_release.py --out DIR       # 指定输出目录（默认 release/）
    python tools/build_release.py --name NAME     # 指定发布目录名（默认 <日期>-<git短哈希>）

产出（release/<name>/）：
    2088BL.hex       Bootloader（J-Link 烧录；内部保留，不随升级文件分发）
    2088_app.hex     应用（485 升级 / host 工具 / J-Link 都用这个）
    2088_app.bin     应用纯二进制（同上，供只认 .bin 的工具）
    2088_full.hex    Bootloader + 应用合并镜像（产线一次性 J-Link 烧录；不含记录页与参数页）
    flash_production.jlink   J-Link Commander 产线一键烧录脚本（生成时写入了绝对路径）
    MANIFEST.txt     版本、大小、CRC32 与烧录说明

注意：Keil 下载/J-Link 烧录保持 "Erase Sectors" 语义即可——本脚本产出的 hex 不覆盖
启动记录页（0x08001E00）与参数页（0x0800FC00）。
"""

import argparse
import datetime
import os
import re
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bl_flash import DEFAULT_UPDATE_KEY, DEFAULT_UPDATE_NONCE, xor_stream  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
DEFAULT_UV4 = r"D:\Keil_v5\UV4\UV4.exe"
PROJECTS = {
    "BL": (REPO / "Bootloader" / "MDK" / "2088BL.uvprojx",
           REPO / "Bootloader" / "MDK" / "Objects" / "2088BL.hex"),
    "APP": (REPO / "App" / "MDK" / "2088.uvprojx",
            REPO / "App" / "MDK" / "Objects" / "2088.hex"),
}
APP_BASE = 0x08002000
APP_SIZE = 0xDC00
BL_BASE = 0x08000000
# 发布镜像绝不能覆盖的保护区：启动记录页 / 参数页（A+B）
RECORD_RANGE = (0x08001E00, 0x08002000)
PARAM_RANGE = (0x0800FC00, 0x08010000)


def overlaps(lo: int, hi: int, start: int, end: int) -> bool:
    return start < hi and lo < end


def run_build(uv4: str, name: str, project: Path) -> None:
    """调用 Keil 命令行全量重编译，检查退出码与日志里的 0 Error(s)。"""
    log = project.parent / ("build_release_%s.log" % name)
    cmd = [uv4, "-r", str(project), "-j0", "-o", log.name]
    print("编译 %s：%s" % (name, " ".join(cmd)))
    proc = subprocess.run(cmd, cwd=str(project.parent),
                          capture_output=True, timeout=300)
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    if proc.returncode != 0 or "0 Error(s)" not in text:
        print(text[-2000:])
        raise SystemExit("%s 编译失败（UV4 退出码 %d），日志：%s"
                         % (name, proc.returncode, log))


def parse_ihex(path: Path) -> dict:
    """Intel HEX → {addr: byte}（与 tools/bl_flash.py 的 load_image 同口径）。"""
    data = {}
    upper = 0
    for line in path.read_text(encoding="ascii", errors="replace").splitlines():
        line = line.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise SystemExit("%s：非 Intel HEX 行 %r" % (path, line[:24]))
        raw = bytes.fromhex(line[1:])
        if (sum(raw) & 0xFF) != 0:
            raise SystemExit("%s：HEX 校验和错误 %r" % (path, line[:24]))
        count, addr, rectype = raw[0], (raw[1] << 8) | raw[2], raw[3]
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
    if not data:
        raise SystemExit("%s：没有数据记录" % path)
    return data


def hex_ranges(data: dict):
    """把 {addr: byte} 折叠成连续区间列表 [(start, bytes), ...]。"""
    ranges = []
    for addr in sorted(data):
        if ranges and addr == ranges[-1][0] + len(ranges[-1][1]):
            ranges[-1][1].append(data[addr])
        else:
            ranges.append([addr, bytearray([data[addr]])])
    return [(start, bytes(chunk)) for start, chunk in ranges]


def ihex_record(rectype: int, addr: int, payload: bytes = b"") -> str:
    body = bytes([len(payload), (addr >> 8) & 0xFF, addr & 0xFF, rectype]) + payload
    return ":" + body.hex().upper() + "%02X" % ((-sum(body)) & 0xFF)


def write_ihex(path: Path, data: dict) -> None:
    """稀疏写出：只写实际有数据的地址（间隔区不产生记录，不覆盖记录页/参数页）。"""
    lines = []
    upper = None
    for start, chunk in hex_ranges(data):
        want = (start >> 16) & 0xFFFF
        if upper != want:
            lines.append(ihex_record(4, 0, bytes([(want >> 8) & 0xFF, want & 0xFF])))
            upper = want
        addr = start & 0xFFFF
        for i in range(0, len(chunk), 16):
            sub = chunk[i:i + 16]
            lines.append(ihex_record(0, addr, sub))
            addr = (addr + len(sub)) & 0xFFFF
            if addr == 0:
                want = (want + 1) & 0xFFFF
                lines.append(ihex_record(4, 0, bytes([(want >> 8) & 0xFF, want & 0xFF])))
                upper = want
    lines.append(ihex_record(1, 0))
    path.write_bytes(("\r\n".join(lines) + "\r\n").encode("ascii"))


def git_info():
    short, dirty = "unknown", ""
    try:
        short = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=str(REPO),
                               capture_output=True, timeout=10).stdout.decode().strip() or short
        st = subprocess.run(["git", "status", "--porcelain"], cwd=str(REPO),
                            capture_output=True, timeout=10).stdout.decode().strip()
        dirty = " (dirty: 有未提交改动)" if st else ""
    except Exception:
        pass
    return short, dirty


def main() -> int:
    parser = argparse.ArgumentParser(description="2088 一键编译发布")
    parser.add_argument("--out", default=str(REPO / "release"), help="输出根目录（默认 release/）")
    parser.add_argument("--name", help="发布子目录名（默认 <日期时间>-<git短哈希>）")
    parser.add_argument("--uv4", default=os.environ.get("UV4EXE", DEFAULT_UV4), help="UV4.exe 路径")
    parser.add_argument("--skip-build", action="store_true", help="不重编译，直接用现有 Objects")
    args = parser.parse_args()

    uv4 = Path(args.uv4)
    if not args.skip_build:
        if not uv4.exists():
            raise SystemExit("找不到 UV4.exe：%s（可用 --uv4 指定）" % uv4)
        for name, (project, _) in PROJECTS.items():
            run_build(str(uv4), name, project)
    else:
        print("跳过编译，直接使用现有 Objects")

    bl_hex_data = parse_ihex(PROJECTS["BL"][1])
    app_hex_data = parse_ihex(PROJECTS["APP"][1])

    bl_ranges = hex_ranges(bl_hex_data)
    app_ranges = hex_ranges(app_hex_data)
    bl_start, bl_bytes = bl_ranges[0]
    app_start, app_bytes = app_ranges[0]
    if bl_start != BL_BASE:
        raise SystemExit("Bootloader 基址 0x%08X != 0x%08X" % (bl_start, BL_BASE))
    if len(bl_ranges) != 1:
        raise SystemExit("Bootloader hex 有多段数据，不符合预期")
    if app_start != APP_BASE:
        raise SystemExit("应用基址 0x%08X != 0x%08X（应用工程 IROM 必须在 0x08002000）" % (app_start, APP_BASE))
    if len(app_ranges) != 1:
        raise SystemExit("应用 hex 有多段数据，不符合预期")
    if len(app_bytes) > APP_SIZE:
        raise SystemExit("应用 %d B 超出应用区 %d B" % (len(app_bytes), APP_SIZE))
    if overlaps(*RECORD_RANGE, app_start, app_start + len(app_bytes)):
        raise SystemExit("应用镜像覆盖了启动记录页 0x08001E00~0x08002000")

    short, dirty = git_info()
    name = args.name or time.strftime("%Y%m%d-%H%M%S") + "-" + short
    out = Path(args.out) / name
    out.mkdir(parents=True, exist_ok=True)

    (out / "2088BL.hex").write_bytes(PROJECTS["BL"][1].read_bytes())
    (out / "2088_app.hex").write_bytes(PROJECTS["APP"][1].read_bytes())
    (out / "2088_app.bin").write_bytes(app_bytes)

    merged = dict(bl_hex_data)
    merged.update(app_hex_data)
    for lo, hi in (RECORD_RANGE, PARAM_RANGE):
        if any(lo <= a < hi for a in merged):
            raise SystemExit("合并镜像覆盖了保护区 0x%08X~0x%08X，拒绝输出" % (lo, hi))
    write_ihex(out / "2088_full.hex", merged)

    # 协议 v3 预加密升级文件：给客户的唯一分发物（上位机直传密文，不含密钥）
    app_crc = zlib.crc32(app_bytes) & 0xFFFFFFFF
    ciphertext = xor_stream(DEFAULT_UPDATE_KEY, DEFAULT_UPDATE_NONCE, 0, app_bytes)
    enc_header = struct.pack("<4sHHII", b"ENC1", 1, 16, len(ciphertext), app_crc)
    (out / "2088_app.enc").write_bytes(enc_header + ciphertext)
    script = "\r\n".join([
        "device CIU32F032x8",
        "si SWD",
        "speed 4000",
        "connect",
        "h",
        'loadfile "%s"' % (out / "2088_full.hex"),
        "r",
        "g",
        "q",
    ]) + "\r\n"
    (out / "flash_production.jlink").write_bytes(script.encode("ascii"))

    enc_note = "（唯一对外分发的升级文件：密文；上位机直传，不含密钥）"
    manifest = "\r\n".join([
        "2088 固件发布包",
        "=" * 40,
        "生成时间: %s" % datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S"),
        "源码: git %s%s" % (short, dirty),
        "",
        "分区: BL 0x08000000(7.5KB) | 启动记录 0x08001E00 | 应用 0x08002000(55KB) | 参数 0x0800FC00",
        "",
        "文件清单:",
        "  2088_app.enc    升级固件（ChaCha20 密文，%d B 明文）%s" % (len(app_bytes), enc_note),
        "  2088BL.hex      Bootloader，%d B（J-Link 烧录；内部保留，不随升级文件分发）" % len(bl_bytes),
        "  2088_app.hex    应用（Intel HEX，明文，%d B）——内部调试 / J-Link 用" % len(app_bytes),
        "  2088_app.bin    应用纯二进制（明文，内部用）",
        "  2088_full.hex   Bootloader+应用 合并镜像（产线一次性 J-Link 烧录；不含记录页/参数页）",
        "  flash_production.jlink  J-Link Commander 产线烧录脚本（内含生成时的绝对路径）",
        "",
        "应用镜像: %d B, CRC32=0x%08X（明文；升级传输时按协议 v3 由工具加密）" % (len(app_bytes), app_crc),
        "",
        "烧录说明:",
        "  - 产线/整机首次烧录: J-Link 打开 flash_production.jlink（或 Commander 里 loadfile 2088_full.hex），",
        "    首次上电 Bootloader 自动采纳应用区内容并写启动记录。",
        "  - 现场升级: host 工具（或 tools/bl_flash.py --port COMx flash 2088_app.hex），",
        "    进升级模式可用 485 指令 0x0022=0x5AA5 或 按住 KEY2+KEY3 上电。",
        "  - Keil/J-Link 保持 Erase Sectors；整片擦除会清掉启动记录与参数。",
        "",
        "协议: v3（DATA 128 B ChaCha20 密文/块）；详见 Bootloader/README.md。",
    ]) + "\r\n"
    (out / "MANIFEST.txt").write_bytes(manifest.encode("utf-8"))

    print()
    print("发布包已生成: %s" % out)
    print("  2088BL.hex     %6d B   (Bootloader)" % len(bl_bytes))
    print("  2088_app.hex   %6d B   (应用, CRC32=0x%08X)" % (len(app_bytes), app_crc))
    print("  2088_full.hex  合并镜像（产线 J-Link 一键烧录）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
