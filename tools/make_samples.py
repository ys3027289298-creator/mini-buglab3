#!/usr/bin/env python3
"""生成 sprintf2 验收用的“真实样本”语料。

输出 acceptance/samples/real_rows.tsv，三列：id<TAB>name<TAB>score。
样本取自一个仓储/设备日志系统的记录命名习惯（网关、库位、探头、
批次、用户、任务号），并刻意覆盖：
  - 原始缺陷复现行（test_sprintf2.c 里的 42 / 长名 / 3.14159）；
  - UTF-8 多字节名称（逐字节透传检查）；
  - 含空格、标点、百分号样字符、超长名称；
  - 三分位舍入边界与特殊浮点（0、-0、负数、极大/极小值由 C 侧差分补充）。
生成是确定性的（固定种子），可重复运行、逐字节复现。
"""
import random
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "acceptance" / "samples" / "real_rows.tsv"

CURATED = [
    (42, "a_reasonably_long_name_for_testing", 3.14159),
    (1, "gateway-edge-01", 23.5),
    (2, "gateway-edge-02", 24.000),
    (3, "warehouse-north-3f", 18.75),
    (4, "huadong-cangku-03-kuwei-wendu-A12", 26.375),
    (5, "华北仓-3号库-温感探头-A12", 26.375),
    (6, "华南仓-2号库-湿度传感器-B07", 61.2),
    (7, "alice", 12.5),
    (8, "bob_the-operator", -4.25),
    (9, "carol.lee@example.com", 99.999),
    (10, "record/2026-12-09/batch-0042", 1234.5678),
    (11, "task:补液流水线#20261209-0091", 3.14159265358979),
    (12, "node-7f3a9c2e-device-calibration", 0.0),
    (13, "node-7f3a9c2e-device-calibration", -0.0),
    (14, "rounding-edge-2.675", 2.675),
    (15, "rounding-edge-2.685", 2.685),
    (16, "half-cent-0.0005", 0.0005),
    (17, "half-cent-0.0015", 0.0015),
    (18, "rating-5.000-perfect", 5.0),
    (19, "rating-0.000-empty", 0.0),
    (20, "latency-p99-probe", 0.0001234),
    (21, "throughput-mbps", 987654.321),
    (22, "negative-temperature-freezer", -28.9999),
    (23, "name with spaces and punctuation!@#$%^&*()", 42.0),
    (24, "percent-field-100%done", 100.0),
    (25, "tab-free-but-unicode-日本語テスト", 7.777),
    (26, "émoji-📦-warehouse", 1.2345),
    (27, "x", 1.0),
    (28, "", 0.5),
    (29, "a" * 64, 64.0),
    (30, "L" * 128, 128.123),
    (31, "long-record-name-" + "0123456789-" * 12, 4096.0),
    (32, "超长记录名-" + "仓储编码" * 20, 88.888),
    (1001, "order-20261209-000001", 19.99),
    (1002, "order-20261209-000002", 29.95),
    (1003, "order-20261209-000003", 0.01),
    (-1, "negative-id-record", -1.5),
    (-2147483648, "int-min-boundary", 0.0),
    (2147483647, "int-max-boundary", 100.0),
]

PREFIXES = ["gw", "wh", "sn", "dev", "batch", "task", "sensor", "probe", "rack", "line"]
WORDS = ["alpha", "beta", "gamma", "delta", "north", "south", "east", "west",
         "cold", "dry", "wet", "main", "backup", "edge", "core", "leaf"]
UNITS = ["A01", "B02", "C03", "D04", "E05", "F06", "G07", "H08"]


def gen_rows(rng):
    rows = list(CURATED)
    for i in range(40, 96):
        pid = 10000 + i
        kind = rng.randrange(4)
        if kind == 0:
            name = f"{rng.choice(PREFIXES)}-{rng.choice(WORDS)}-{rng.choice(UNITS)}-{rng.randrange(1000, 9999)}"
        elif kind == 1:
            name = f"record-{rng.choice(WORDS)}-{rng.randrange(0, 10**6):06d}"
        elif kind == 2:
            # 混合长度与字符的名称（仍不含 TAB/NUL/换行）
            base = "".join(rng.choice("abcdefghijklmnopqrstuvwxyz0123456789-_")
                           for _ in range(rng.randrange(4, 80)))
            name = f"{rng.choice(PREFIXES)}-{base}"
        else:
            name = f"库位-{rng.choice(WORDS)}-{rng.randrange(1, 40):02d}区-{rng.choice(UNITS)}"
        score = rng.uniform(-50.0, 500.0)
        if i % 17 == 0:
            score = rng.choice([3.14159, 2.675, 0.0005, 99.9999, -0.0, 123456.789])
        rows.append((pid, name, score))
    return rows


def fmt_score(x: float) -> str:
    # 用 repr 给出足够精度的十进制；C 侧 strtod 还原为同一个 double，
    # 再由 row_format 的 %.3f 与参考 sprintf 做字节比对。
    return repr(x)


def main():
    rng = random.Random(20261209)
    rows = gen_rows(rng)
    OUT.parent.mkdir(parents=True, exist_ok=True)
    with OUT.open("w", encoding="utf-8", newline="\n") as f:
        f.write("# sprintf2 真实样本语料（确定性生成，种子 20261209）\n")
        f.write("# 列: id<TAB>name<TAB>score ；由 tools/make_samples.py 生成\n")
        for rid, name, score in rows:
            assert "\t" not in name and "\n" not in name
            f.write(f"{rid}\t{name}\t{fmt_score(score)}\n")
    print(f"wrote {len(rows)} rows -> {OUT}")


if __name__ == "__main__":
    main()
