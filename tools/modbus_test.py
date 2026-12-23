#!/usr/bin/env python3
"""2088 RS485 / Modbus RTU 从站测试脚本（草案 v0 寄存器表）。

用法示例：
    python tools/modbus_test.py --port COM5                 # 冒烟测试（读实时/参数/快照）
    python tools/modbus_test.py --port COM5 --parity E      # 8E1（Pty=1）
    python tools/modbus_test.py --port COM5 --scan          # 扫描从站地址与波特率
    python tools/modbus_test.py --port COM5 --cal           # 交互式跑一遍 485 标定（设备自采）
    python tools/modbus_test.py --port COM5 --bootloader    # 让应用复位进 Bootloader 升级模式
    python tools/modbus_test.py --port COM5 --reset         # 让设备软复位（0x0023）
    python tools/modbus_test.py --crc "01 03 00 00 00 01"   # 只补 CRC，不连设备

寄存器表见 ../DOC/Modbus寄存器表_2088_草案.md。
注意：写参数为事务式校验并落盘（约 3~5 ms），脚本只改 dot 并恢复原值。
"""

import argparse
import struct
import sys
import time

try:
    import serial
except ImportError:  # pragma: no cover
    serial = None

BAUD_CODES = {0: 1200, 1: 2400, 2: 4800, 3: 9600,
              4: 19200, 5: 38400, 6: 57600, 7: 115200}

# 单位换算系数 (mul, div)，与固件 app_measure.c 的 s_unit_factors 一致
UNIT_FACTORS = [
    (1, 1000), (1, 1), (1000, 1), (1, 100), (10, 1),
    (1450377, 10000000), (1019716, 10000000), (1019716, 10000),
    (1019716, 100000000), (1019716, 10000000), (1019716, 10000),
]

REG_VERSION = 0x0000
REG_STATUS = 0x0001
REG_PRESSURE = 0x0002
REG_RAW_LO = 0x0004
REG_RAW_HI = 0x0005
REG_TEMP = 0x0006
REG_MODEL = 0x0007
REG_ADDR = 0x0015
REG_BAUD = 0x0016
REG_PARITY = 0x0017
REG_FILTER = 0x0018
REG_ZERO = 0x0019
REG_USER_UNIT = 0x001A
REG_USER_DOT = 0x001B
REG_SHO = 0x001C
REG_ALARM = 0x001D
REG_COE = 0x001E
REG_ENDIAN = 0x001F
REG_OFS = 0x0030
REG_RANGE_LOW = 0x0031
REG_RANGE_HIGH = 0x0032
REG_OUT_LOW = 0x0033
REG_OUT_HIGH = 0x0034
REG_PGA = 0x0035
REG_LIN = 0x0036
REG_ZRO = 0x0037
REG_FACTORY_UNIT = 0x0038
REG_FACTORY_DOT = 0x0039
REG_ZERO_CMD = 0x0020
REG_FACTORY_CMD = 0x0021
REG_BOOT_CMD = 0x0022
REG_RESET_CMD = 0x0023

REG_CAL_CTRL = 0x0200
REG_CAL_M = 0x0201
REG_CAL_N = 0x0202
REG_CAL_ACT = 0x0203
REG_CAL_TI = 0x0204
REG_CAL_PI = 0x0205
REG_CAL_STATE = 0x0206
REG_CAL_FAIL = 0x0207
REG_CAL_PROGRESS = 0x0208
REG_CAL_PRESSURE = 0x0209

ACTION_MAGIC = 0x5AA5


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def with_crc(pdu: bytes) -> bytes:
    crc = crc16(pdu)
    return pdu + bytes((crc & 0xFF, crc >> 8))


def s16(value: int) -> int:
    return value - 0x10000 if value >= 0x8000 else value


def dot_limit(unit: int, range_low_kpa: int, range_high_kpa: int) -> int:
    """与固件 app_measure_dot_limit 同口径：当前单位/量程允许的最大 dot。"""
    if not (0 <= unit < len(UNIT_FACTORS)):
        unit = 0
    mul, div = UNIT_FACTORS[unit]
    max_p = max(abs(range_low_kpa), abs(range_high_kpa))
    for d in (4, 3, 2, 1):
        scaled = (max_p * mul * (10 ** d) + div // 2) // div
        if scaled <= 99999:
            return d
    return 0


class Modbus:
    def __init__(self, port: str, baud: int, addr: int, timeout: float = 0.3,
                 parity: str = "N"):
        self.addr = addr
        parity = parity.upper()
        if parity not in ("N", "E", "O"):
            raise ValueError("parity 必须是 N/E/O")
        self.port = serial.Serial(port, baudrate=baud, bytesize=8, parity=parity,
                                  stopbits=1, timeout=timeout)
        time.sleep(0.05)

    def close(self):
        self.port.close()

    def _transact(self, pdu: bytes) -> bytes:
        frame = with_crc(bytes((self.addr,)) + pdu)
        self.port.reset_input_buffer()
        self.port.write(frame)
        self.port.flush()

        # 响应按功能码长度收：异常帧 5 B，读 5+2N，写单个回显 8，写多个 8
        head = self._read(2)
        if len(head) != 2:
            return b""
        if head[1] & 0x80:
            rest = self._read(3)
        elif head[1] in (0x03, 0x04):
            byte_count = self._read(1)
            if len(byte_count) != 1:
                return b""
            rest = byte_count + self._read(byte_count[0] + 2)
        else:
            rest = self._read(6)
        frame = head + rest
        if len(frame) < 5:
            return b""
        if crc16(frame[:-2]) != struct.unpack("<H", frame[-2:])[0]:
            raise RuntimeError("应答 CRC 错误: " + frame.hex(" "))
        return frame

    def _read(self, count: int) -> bytes:
        data = b""
        deadline = time.time() + 1.0
        while len(data) < count and time.time() < deadline:
            chunk = self.port.read(count - len(data))
            if chunk:
                data += chunk
                deadline = time.time() + 0.2
        return data

    def read(self, start: int, count: int):
        frame = self._transact(bytes((0x03,)) + struct.pack(">HH", start, count))
        if not frame:
            raise RuntimeError("无应答")
        if frame[1] & 0x80:
            raise RuntimeError(f"异常码 {frame[2]}")
        values = struct.unpack(">" + "H" * count, frame[3:3 + 2 * count])
        return list(values)

    def write(self, index: int, value: int):
        frame = self._transact(bytes((0x06,)) + struct.pack(">HH", index, value & 0xFFFF))
        if not frame:
            raise RuntimeError("无应答")
        if frame[1] & 0x80:
            raise RuntimeError(f"异常码 {frame[2]}")
        return frame

    def write_many(self, start: int, values):
        payload = b"".join(struct.pack(">H", v & 0xFFFF) for v in values)
        pdu = bytes((0x10,)) + struct.pack(">HHB", start, len(values), len(payload)) + payload
        frame = self._transact(pdu)
        if not frame:
            raise RuntimeError("无应答")
        if frame[1] & 0x80:
            raise RuntimeError(f"异常码 {frame[2]}")
        return frame


def decode_status(bits: int) -> str:
    names = ["采样有效", "已标定", "饱和", "温度有效", "标定会话"]
    return ",".join(n for i, n in enumerate(names) if bits & (1 << i)) or "无"


def smoke(modbus: Modbus):
    version = modbus.read(REG_VERSION, 1)[0]
    status = modbus.read(REG_STATUS, 1)[0]
    live = modbus.read(REG_PRESSURE, 5)
    model = modbus.read(REG_MODEL, 1)[0]
    params = modbus.read(REG_ADDR, 11)

    baud_code = params[1]
    addr_code = params[0]
    print(f"协议版本     : 0x{version:04X}")
    print(f"状态位       : 0x{status:04X} ({decode_status(status)})")
    print(f"压力         : {s16(live[0]) / 100:.2f} MPa")
    print(f"原始码       : {s16(live[2]) | (s16(live[3]) << 16)}")
    print(f"温度         : {'--' if live[4] == 0x8000 else f'{s16(live[4]) / 10:.1f} ' + '℃'}")
    print(f"模型         : m={model >> 8} n={model & 0xFF}" + ("（无模型）" if model == 0 else ""))
    print("参数 0x0015~0x001F:")
    print(f"  Adr={addr_code} bot={BAUD_CODES.get(baud_code, baud_code)} Pty={params[2]} "
          f"Unt={params[5]} dot={params[6]} SHO={params[7]} dAL={params[8]} "
          f"COE={params[9]}x0.0001 LAg={params[10]} FIL={params[3]} "
          f"zero={s16(params[4]) / 100:.2f} MPa")

    # 写 dot 再恢复：同时验证写参数 + 落盘 + 回读（按当前单位/量程选合法值）
    range_kpa = modbus.read(REG_RANGE_LOW, 2)
    limit = dot_limit(params[5], s16(range_kpa[0]) * 10, s16(range_kpa[1]) * 10)
    dot = s16(params[6])
    if limit >= 1:
        target = 1 if dot != 1 else 0
    else:
        target = 0
    modbus.write(REG_USER_DOT, target)
    if s16(modbus.read(REG_USER_DOT, 1)[0]) != target:
        raise RuntimeError("dot 写入后回读不一致")
    modbus.write(REG_USER_DOT, dot)
    if s16(modbus.read(REG_USER_DOT, 1)[0]) != dot:
        raise RuntimeError("dot 恢复失败")
    print(f"写参数回读   : OK（dot 写入 {target} 再恢复原值 {dot}，当前上限 {limit}）")

    # 越界写应回异常 03（dot 范围 0~4）
    try:
        modbus.write(REG_USER_DOT, 5)
        raise RuntimeError("越界写没有返回异常")
    except RuntimeError as exc:
        if "异常码 3" not in str(exc):
            raise
    print("越界写       : OK（异常 03）")

    # FC16 含动作寄存器应整帧异常 03（动作只允许 FC06）
    try:
        modbus.write_many(REG_ZERO_CMD, [ACTION_MAGIC])
        raise RuntimeError("FC16 动作写没有返回异常")
    except RuntimeError as exc:
        if "异常码 3" not in str(exc):
            raise
    print("FC16 动作拒绝: OK（异常 03）")


def scan(port: str, parity: str = "N"):
    print(f"扫描从站地址 1~247（校验 {parity}，每档波特率 0.08 s 超时）...")
    for baud in sorted(set(BAUD_CODES.values())):
        try:
            dev = Modbus(port, baud, 1, timeout=0.08, parity=parity)
        except Exception as exc:
            print(f"  波特率 {baud} 打不开串口: {exc}")
            continue
        try:
            for addr in range(1, 248):
                dev.addr = addr
                try:
                    values = dev.read(REG_VERSION, 1)
                    print(f"  找到设备：波特率 {baud}，地址 {addr}，版本 0x{values[0]:04X}")
                    return
                except Exception:
                    pass
        finally:
            dev.close()
    print("  未找到设备（检查接线/DE 方向/供电/校验位）")


def wait_state(modbus: Modbus, target: int, timeout: float = 40.0) -> int:
    deadline = time.time() + timeout
    last = -1
    while time.time() < deadline:
        state = modbus.read(REG_CAL_STATE, 1)[0]
        if state != last:
            progress = modbus.read(REG_CAL_PROGRESS, 1)[0]
            print(f"    状态={state} 进度={progress & 0xFF}/{progress >> 8}")
            last = state
        if state == target:
            return state
        if state == 4:
            fail = s16(modbus.read(REG_CAL_FAIL, 1)[0])
            print(f"    失败，原因 {fail}")
            return state
        time.sleep(0.2)
    print("    等待超时")
    return last


def calibration(modbus: Modbus):
    m = int(input("压力点数 m (3~8, 默认 5): ") or "5")
    n = int(input("温度点数 n (1~7, 默认 3): ") or "3")
    modbus.write(REG_CAL_M, m)
    modbus.write(REG_CAL_N, n)
    modbus.write(REG_CAL_CTRL, 1)
    print(f"会话已开始：m={m} n={n}")

    # 压力点全网格共用，开机先全部设定
    for pi in range(m):
        value = int(input(f"第 {pi} 个压力点（0.01 MPa，如 500 = 5.00 MPa）: "))
        modbus.write(REG_CAL_PI, pi)
        modbus.write(REG_CAL_PRESSURE, value)

    for ti in range(n):
        input(f"第 {ti} 个温度点：恒温后回车开始采集...")
        modbus.write(REG_CAL_TI, ti)
        modbus.write(REG_CAL_ACT, 10)
        if wait_state(modbus, 0) == 4:
            return
        for pi in range(m):
            input(f"  第 {ti} 行第 {pi} 个压力点：加/减压稳定后回车...")
            modbus.write(REG_CAL_TI, ti)
            modbus.write(REG_CAL_PI, pi)
            modbus.write(REG_CAL_ACT, 11)
            if wait_state(modbus, 0) == 4:
                return

    print("网格录满，开始拟合（最长约 100 ms）")
    modbus.write(REG_CAL_ACT, 12)
    if wait_state(modbus, 3) != 3:
        return
    print("拟合完成，模型阶数见 0x0007")
    if input("提交标定？(y/N): ").lower() == "y":
        modbus.write(REG_CAL_ACT, 13)
        print("已提交：模型写入参数、零点清零、落盘")
    else:
        modbus.write(REG_CAL_CTRL, 2)
        print("已放弃")


def main() -> int:
    parser = argparse.ArgumentParser(description="2088 Modbus RTU 从站测试")
    parser.add_argument("--port", help="串口，如 COM5 / /dev/ttyUSB0")
    parser.add_argument("--baud", type=int, default=9600)
    parser.add_argument("--addr", type=int, default=1)
    parser.add_argument("--parity", choices=("N", "E", "O"), default="N",
                        help="校验位：N=无校验 / E=偶校验 / O=奇校验")
    parser.add_argument("--scan", action="store_true", help="扫描地址与波特率")
    parser.add_argument("--cal", action="store_true", help="交互式 485 标定（设备自采）")
    parser.add_argument("--bootloader", action="store_true", help="写动作寄存器 0x0022 让应用复位进 Bootloader")
    parser.add_argument("--reset", action="store_true", help="写动作寄存器 0x0023 让设备软复位（回正常固件）")
    parser.add_argument("--crc", help="给十六进制帧补 CRC，例如 \"01 03 00 00 00 01\"")
    args = parser.parse_args()

    if args.crc:
        data = bytes(int(x, 16) for x in args.crc.replace(",", " ").split())
        print(with_crc(data).hex(" ").upper())
        return 0

    if serial is None:
        print("需要 pyserial：pip install pyserial", file=sys.stderr)
        return 1
    if not args.port:
        parser.error("--port 必填（或用 --crc/--scan）")

    if args.scan:
        scan(args.port, args.parity)
        return 0

    modbus = Modbus(args.port, args.baud, args.addr, parity=args.parity)
    try:
        if args.bootloader:
            try:
                modbus.write(REG_BOOT_CMD, ACTION_MAGIC)
                print("已发送进入 Bootloader 指令，设备将复位进入升级模式")
                print("随后用 python tools/bl_flash.py --port ... flash 固件.hex 刷写")
            except RuntimeError as exc:
                print(f"未收到应答（{exc}）：设备可能已在 Bootloader，直接改用 tools/bl_flash.py")
        elif args.reset:
            try:
                modbus.write(REG_RESET_CMD, ACTION_MAGIC)
                print("已发送软复位指令，设备将复位回正常固件")
            except RuntimeError as exc:
                print(f"未收到应答（{exc}）：设备可能不在应用模式")
        elif args.cal:
            calibration(modbus)
        else:
            smoke(modbus)
    finally:
        modbus.close()

    return 0


if __name__ == "__main__":
    sys.exit(main())
