#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
多点标定 / 温度补偿曲面拟合的参考实现（与 App/Source/sensor_cal.c 同口径）。

用途：
  1. --synthetic：用已知系数生成合成网格，验证两阶段最小二乘和反解；
  2. --csv FILE ：读取本项目自己的标定数据（p,t,u 三列）并拟合并输出系数。
                 板端 P96 标定结束时会逐点打印 "cal: p,t,u"，把 RTT 输出直接存成文件也可以。

不使用文章的数据表；单位约定与固件一致：
  p 压力 0.01 MPa，t 温度 0.1 ℃，u CS1237 滤波后的原始码。

算法：
  第一阶段：每个温度点拟合 u(p) = Σ k[a]·p̂^a
  第二阶段：每个压力系数拟合 k_a(t) = Σ c[a][b]·t̂^b
  p̂ = (p-pc)/ph，t̂ = (t-tc)/th，归一化到 [-1,1]。
  在线：牛顿迭代解 Σ k_a(t)·p̂^a = u；|p̂|>1 时用端点切线线性外推。
"""

import argparse
import csv
import math
import sys

M_MAX = 3
N_MAX = 3
P_POINTS_MAX = 8
T_POINTS_MAX = 7
MAX_ERROR_PERMILLE = 5          # 0.5% 量程
MIN_PIVOT = 1.0e-6


class FitError(Exception):
    """拟合/校验失败。"""


def round_half_away(x):
    """与 C 侧 (x>=0 ? x+0.5 : x-0.5) 的取整一致。"""
    return int(math.floor(x + 0.5)) if x >= 0.0 else int(math.ceil(x - 0.5))


def solve(a, b):
    """部分主元高斯消元（Gauss-Jordan），a 为 n×n，b 为 n。"""
    n = len(b)
    m = [list(a[i]) + [b[i]] for i in range(n)]

    for col in range(n):
        pivot = max(range(col, n), key=lambda r: abs(m[r][col]))
        if abs(m[pivot][col]) < MIN_PIVOT:
            raise FitError("singular normal equations")
        if pivot != col:
            m[col], m[pivot] = m[pivot], m[col]

        for row in range(n):
            if row == col:
                continue
            factor = m[row][col] / m[col][col]
            if factor != 0.0:
                for k in range(col, n + 1):
                    m[row][k] -= factor * m[col][k]

    for row in range(n):
        if abs(m[row][row]) < MIN_PIVOT:
            raise FitError("singular normal equations")
        m[row][n] /= m[row][row]

    return [m[i][n] for i in range(n)]


def normalize(ps, ts, n):
    """与 C 侧一致：中心 = 首点 + span/2，半宽 = (span+1)/2。"""
    span = ps[-1] - ps[0]
    pc = ps[0] + span // 2
    ph = (span + 1) // 2
    if ph <= 0:
        raise FitError("pressure span is zero")

    if n == 1 or len(ts) == 1:
        tc, th = ts[0], 1
    else:
        span = ts[-1] - ts[0]
        tc = ts[0] + span // 2
        th = (span + 1) // 2
        if th <= 0:
            raise FitError("temperature span is zero")

    return pc, ph, tc, th


def fit_stage1(ps, ts, us, pc, ph, m):
    """逐温度点拟合 u(p)，返回 k[a][j]。"""
    k = [[0.0] * len(ts) for _ in range(m)]

    for j in range(len(ts)):
        a = [[0.0] * m for _ in range(m)]
        b = [0.0] * m

        for i, p in enumerate(ps):
            pn = (p - pc) / ph
            pw = [pn ** e for e in range(m)]
            for r in range(m):
                for c in range(m):
                    a[r][c] += pw[r] * pw[c]
                b[r] += us[i][j] * pw[r]

        sol = solve(a, b)
        for r in range(m):
            k[r][j] = sol[r]

    return k


def fit_stage2(ts, tc, th, k, m, n):
    """逐压力系数拟合 k_a(t)，返回 c[a][b]。"""
    c = [[0.0] * n for _ in range(m)]

    for r in range(m):
        if n == 1:
            c[r][0] = k[r][0]
            continue

        a = [[0.0] * n for _ in range(n)]
        b = [0.0] * n

        for j, t in enumerate(ts):
            tn = (t - tc) / th
            tw = [tn ** e for e in range(n)]
            for x in range(n):
                for y in range(n):
                    a[x][y] += tw[x] * tw[y]
                b[x] += k[r][j] * tw[x]

        sol = solve(a, b)
        for x in range(n):
            c[r][x] = sol[x]

    return c


def model_coefficients(c, m, n, tn):
    """k_a(t) = Σ c[a][b]·t̂^b。"""
    return [sum(c[a][b] * (tn ** b) for b in range(n)) for a in range(m)]


def eval_pressure(c, pc, ph, tc, th, m, n, raw, t):
    """由原始码和温度反解压力，返回 (pressure, extrapolated)。"""
    tn = (t - tc) / th
    k = model_coefficients(c, m, n, tn)

    x = (raw - k[0]) / k[1] if abs(k[1]) > MIN_PIVOT else 0.0
    converged = False

    for _ in range(8):
        f = sum(k[a] * (x ** a) for a in range(m)) - raw
        df = sum(a * k[a] * (x ** (a - 1)) for a in range(1, m))
        if abs(df) < MIN_PIVOT:
            break
        dx = f / df
        x -= dx
        if abs(dx) < 1.0e-5:
            converged = True
            break
        if x < -4.0 or x > 4.0:
            break

    extrapolated = False

    if not converged:
        edge = 1.0 if raw >= k[0] else -1.0
        extrapolated = True
    elif abs(x) > 1.0:
        edge = 1.0 if x >= 0.0 else -1.0
        extrapolated = True
    else:
        edge = None

    if edge is not None:
        u_edge = sum(k[a] * (edge ** a) for a in range(m))
        slope = sum(a * k[a] * (edge ** (a - 1)) for a in range(1, m))
        if abs(slope) < MIN_PIVOT:
            return None, True
        x = edge + (raw - u_edge) / slope

    if n > 1 and (tn < -1.0 or tn > 1.0):
        extrapolated = True

    return round_half_away(pc + x * ph), extrapolated


def check_monotonic(c, m, n):
    for probe in (-1.0, 0.0, 1.0):
        k = model_coefficients(c, m, n, probe)
        slopes = []
        for i in range(21):
            pn = -1.0 + 2.0 * i / 20.0
            slopes.append(sum(a * k[a] * (pn ** (a - 1)) for a in range(1, m)))

        if not (all(s > 0.0 for s in slopes) or all(s < 0.0 for s in slopes)):
            raise FitError("non-monotonic surface (du/dp changes sign)")

        max_abs = max(abs(s) for s in slopes)
        min_abs = min(abs(s) for s in slopes)
        if max_abs <= 0.0 or min_abs < 0.01 * max_abs:
            raise FitError("surface is too flat (du/dp near zero)")


def fit(ps, ts, us, m, n, verbose=False):
    """两阶段最小二乘 + 单调性/回代精度校验，返回 (c, pc, ph, tc, th, max_err_001)。"""
    if len(ps) < m or len(ts) < n:
        raise FitError("not enough points for the requested orders")

    pc, ph, tc, th = normalize(ps, ts, n)
    k = fit_stage1(ps, ts, us, pc, ph, m)
    c = fit_stage2(ts, tc, th, k, m, n)

    check_monotonic(c, m, n)

    max_err_01 = 0
    for i, p in enumerate(ps):
        for j, t in enumerate(ts):
            pv, _ = eval_pressure(c, pc, ph, tc, th, m, n, us[i][j], t)
            if pv is None:
                raise FitError("root not found during back-substitution")
            max_err_01 = max(max_err_01, abs(pv - p))

    span_001 = ph * 2 * 10
    limit_001 = max(1, span_001 * MAX_ERROR_PERMILLE // 1000)
    max_err_001 = max_err_01 * 10

    if verbose:
        print("  fit m=%d n=%d max_err=%d (0.001 MPa), limit=%d"
              % (m, n, max_err_001, limit_001))

    if max_err_001 > limit_001:
        raise FitError("accuracy check failed: %d > %d (0.001 MPa)"
                       % (max_err_001, limit_001))

    return c, pc, ph, tc, th, max_err_001


def fit_auto(ps, ts, us):
    """按 (3,3)→(3,2)→(2,3)→(2,2) 从高阶到低阶尝试，返回第一个达标模型（与固件一致）。"""
    max_m = min(M_MAX, len(ps))
    max_n = min(N_MAX, len(ts))
    n_min = 2 if max_n >= 2 else 1      # 有 2 个以上温度点时不考虑 n=1
    first = None

    for n in range(max_n, n_min - 1, -1):
        for m in range(max_m, 1, -1):
            try:
                model = fit(ps, ts, us, m, n)
                return (m, n) + model
            except FitError as exc:
                if first is None:
                    first = str(exc)

    raise FitError("all orders failed; first error: %s" % first)


def print_model(c, m, n, pc, ph, tc, th):
    print("  normalization: p_center=%d p_half=%d t_center=%d t_half=%d"
          % (pc, ph, tc, th))
    print("  C[a][b]:")
    for a in range(m):
        print("    [" + ", ".join("%.6f" % c[a][b] for b in range(n)) + "]")


def synthetic():
    """合成数据自检：已知 C → 生成 5×4 网格 → 拟合 → 反解。"""
    c_true = [
        [12000.0, 400.0, 800.0],
        [9000.0, -250.0, 40.0],
        [1500.0, 120.0, -300.0],
    ]
    ps = [0, 2500, 5000, 7500, 10000]
    ts = [-400, 0, 400, 800]
    pc, ph, tc, th = 5000, 5000, 200, 600

    us = [[round_half_away(sum(c_true[a][b] * ((p - pc) / ph) ** a * ((t - tc) / th) ** b
                               for a in range(M_MAX) for b in range(N_MAX)))
           for t in ts] for p in ps]

    print("=== synthetic ===")
    c, fpc, fph, ftc, fth, max_err = fit(ps, ts, us, 3, 3, verbose=True)
    print_model(c, 3, 3, fpc, fph, ftc, fth)

    max_coef_err = max(abs(c[a][b] - c_true[a][b])
                       for a in range(3) for b in range(3))
    print("  max |C - C_true| = %.6f" % max_coef_err)

    max_p_err = 0
    for i, p in enumerate(ps):
        for j, t in enumerate(ts):
            pv, _ = eval_pressure(c, fpc, fph, ftc, fth, 3, 3, us[i][j], t)
            max_p_err = max(max_p_err, abs(pv - p))
    print("  max |p_eval - p_true| = %d (0.01 MPa)" % max_p_err)

    am, an, ac, apc, aph, atc, ath, aerr = fit_auto(ps, ts, us)
    print("  auto: m=%d n=%d max_err=%d (0.001 MPa)" % (am, an, aerr))

    ok = (max_coef_err < 1.0 and max_p_err <= 1 and aerr <= 1)
    print("  %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def load_csv(path):
    """读取 p,t,u 三列；允许表头和 # 注释；单位 0.01 MPa / 0.1 ℃ / 原始码。

    也接受直接把板端 RTT 输出存成的文件：P96 标定结束时会逐点打印 "cal: p,t,u"，
    这里的 "cal:" 前缀会被去掉，其它无法解析成三个数字的行（状态行、menu: 日志）跳过。
    """
    rows = []
    with open(path, "r", newline="", encoding="utf-8-sig") as handle:
        for raw_row in csv.reader(handle):
            if not raw_row:
                continue
            row = list(raw_row)
            head = row[0].strip()
            if head.startswith("#"):
                continue
            if head.lower().startswith("cal:"):
                row[0] = head[len("cal:"):].strip()
            try:
                p = float(row[0])
                t = float(row[1])
                u = float(row[2])
            except (ValueError, IndexError):
                continue                  # 表头、日志行或坏行
            rows.append((round_half_away(p), round_half_away(t), round_half_away(u)))

    if not rows:
        raise FitError("no data rows")

    ps = sorted({row[0] for row in rows})
    ts = sorted({row[1] for row in rows})

    if len(ps) > P_POINTS_MAX or len(ts) > T_POINTS_MAX:
        raise FitError("too many points: M=%d (max %d), N=%d (max %d)"
                       % (len(ps), P_POINTS_MAX, len(ts), T_POINTS_MAX))

    grid = {}
    for p, t, u in rows:
        if (p, t) in grid:
            raise FitError("duplicate grid point p=%d t=%d" % (p, t))
        grid[(p, t)] = u

    for p in ps:
        for t in ts:
            if (p, t) not in grid:
                raise FitError("missing grid point p=%d t=%d" % (p, t))

    us = [[grid[(p, t)] for t in ts] for p in ps]
    return ps, ts, us


def run_csv(path):
    print("=== csv: %s ===" % path)
    ps, ts, us = load_csv(path)
    print("  M=%d N=%d" % (len(ps), len(ts)))

    m, n, c, pc, ph, tc, th, max_err = fit_auto(ps, ts, us)
    print("  fit m=%d n=%d max_err=%d (0.001 MPa)" % (m, n, max_err))
    print_model(c, m, n, pc, ph, tc, th)
    return 0


def main():
    parser = argparse.ArgumentParser(description="多点标定/温度补偿曲面拟合参考实现")
    parser.add_argument("--synthetic", action="store_true", help="合成数据自检（默认）")
    parser.add_argument("--csv", metavar="FILE", help="读取本项目标定数据 p,t,u 三列")
    args = parser.parse_args()

    try:
        if args.csv:
            return run_csv(args.csv)
        return synthetic()
    except FitError as exc:
        print("ERROR: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
