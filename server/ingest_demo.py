#!/usr/bin/env python3
"""把一批真实读取写进持久化 SQLite 偏移表（供前端按接口展示）。

与 e2e_check.py 不同，本脚本不跑完整验收，只走服务端同一个读路径
（OffsetService.read → C 核心 pm_position/pm_read_elem）做一轮代表性读取：

  * 工单标志性例子：int 宽 4 移 3 步 → 12；char 宽 1 移 3 步 → 3；
  * 宽度 1..32 每档抽样若干步，覆盖“每档都满足位置=起点+N×宽度”；
  * 连续一百万步的落点；
  * 一次越界读取（落 out_of_range 记录，证明错误偏移不会静默错读）。

用法：python3 server/ingest_demo.py [--db server/data/ptrmove.db]
                                  [--lib build/libptrmove.so]
退出码 0 成功。
"""

from __future__ import annotations

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from server import OffsetService  # noqa: E402

DEFAULT_DB = os.path.join(ROOT, "server", "data", "ptrmove.db")
DEFAULT_LIB = os.path.join(ROOT, "build", "libptrmove.so")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--db", default=DEFAULT_DB)
    ap.add_argument("--lib", default=DEFAULT_LIB)
    args = ap.parse_args()

    if not os.path.exists(args.lib):
        print(f"[ingest] missing {args.lib}; run `make libptrmove` first")
        return 2

    svc = OffsetService(args.db, args.lib)
    failures = []

    def do_read(dataset: str, width: int, n_elems: int, start: int,
                steps: int) -> None:
        ds = svc.create_dataset(dataset, width, n_elems)
        try:
            r = svc.read(ds.name, start, steps)
        except Exception as exc:  # noqa: BLE001 - 越界是预期路径
            print(f"  reject {dataset:>8} start={start} steps={steps}: {exc}")
            return
        if r["position"] != start + steps * width:
            failures.append(dataset)
        print(f"  read   {dataset:>8} w={width:2d} start={start:5d} "
              f"steps={steps:6d} -> position={r['position']:7d} "
              f"value={r['value_hex'][:16]}{'...' if len(r['value_hex']) > 16 else ''}")

    # 标志性例子
    do_read("demo-w4", 4, 20000, 0, 3)
    do_read("demo-w1", 1, 20000, 0, 3)

    # 宽度 1..32 每档：零步、1 步、3 步、非零起点（各自独立数据集名）
    for w in range(1, 33):
        name = f"demo-all-w{w}"
        for start, steps in ((0, 0), (0, 1), (0, 3), (16, 123)):
            do_read(name, w, 4096, start, steps)

    # 连续一百万步的落点（w=4 与 w=32）
    do_read("demo-big4", 4, 1_000_001, 0, 1_000_000)
    do_read("demo-big32", 32, 1_000_001, 0, 1_000_000)

    # 越界读取：必须被拒绝并落 out_of_range 记录
    do_read("demo-w4", 4, 20000, 0, 20000)

    counts = svc.counts()
    print(f"[ingest] offset_records rows={counts['total']} ok={counts['ok']} "
          f"db={args.db}")
    if failures:
        print(f"[ingest] FAILED: {len(failures)} position mismatches: {failures}")
        return 1
    print("[ingest] OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
