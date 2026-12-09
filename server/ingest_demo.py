#!/usr/bin/env python3
"""ingest_demo.py —— 模拟服务端写路径的真实分配流量并落分配表。

场景对应工单描述：零字节调用一天几百次（这里用 --zeros 300 复现），
其余为 1 字节以上的正常写缓冲。每次分配都经 C 核心并写入 SQLite
alloc_records；零字节只记录、不在 Python 进程内写（其写失败语义由
tests/test_alloc0_accept.c 与 server/e2e_check.py 的子进程探针覆盖）。

用法：
  python3 server/ingest_demo.py [--zeros 300] [--mixed 120]
                                [--db server/data/alloc_demo.db]
"""
from __future__ import annotations

import argparse
import random
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import alloc_bridge as bridge  # noqa: E402
from db import AllocDB  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--zeros", type=int, default=300, help="零字节分配次数（模拟一天几百次）")
    ap.add_argument("--mixed", type=int, default=120, help="非零分配次数")
    ap.add_argument("--db", default=str(Path(__file__).resolve().parent / "data" / "alloc_demo.db"))
    args = ap.parse_args()

    bridge._load()
    db = AllocDB(args.db)
    rng = random.Random(20261210)
    t0 = time.perf_counter()
    zero_ok = 0
    mixed_ok = 0
    overflow = 0

    # 零字节流：n=0, elem 常见为 16（与最初复现调用一致），也混入 elem=1。
    for i in range(args.zeros):
        elem = 16 if i % 3 else 1
        h = bridge.allocate(0, elem)
        assert h.is_zero_guard and h.bytes == 0
        db.insert(n=h.n, elem=h.elem, requested_bytes=0, result_kind="zero_guard",
                  ptr_hex=f"0x{h.ptr:x}", usable_size=0,
                  note="write-path zero request; write blocked by read-only guard")
        h.free()
        zero_ok += 1

    # 正常写缓冲：档位在 1..64KiB 之间随机，写满请求字节并做金丝雀检查。
    sizes = [1, 2, 3, 7, 16, 32, 64, 128, 256, 512, 1024, 4096, 16384, 65536]
    for i in range(args.mixed):
        s = sizes[rng.randrange(len(sizes))]
        h = bridge.allocate(s, 1)
        payload = bytes((j * 31 + i) & 0xFF for j in range(min(s, 256)))
        h.write(payload[:min(s, len(payload))])
        if s <= 256:
            assert h.read(s) == payload[:s]
        else:
            h.write(b"\x5a", s - 1)
            assert h.read(1, s - 1) == b"\x5a"
        if h.check_canary() != 0:
            overflow += 1
        db.insert(n=h.n, elem=h.elem, requested_bytes=s, result_kind="block",
                  ptr_hex=f"0x{h.ptr:x}", usable_size=h.usable,
                  note="write-path buffer")
        h.free()
        mixed_ok += 1

    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    summary = db.requested_size_summary()
    kinds = db.counts_by_kind()
    print(f"ingest demo: zero={zero_ok} mixed={mixed_ok} canary_bad={overflow} "
          f"elapsed={elapsed_ms:.1f}ms db={args.db}")
    print(f"db summary: {summary} kinds={kinds}")
    print("INGEST_DEMO PASS" if overflow == 0 and zero_ok == args.zeros
          and mixed_ok == args.mixed else "INGEST_DEMO FAIL")
    db.close()
    return 0 if overflow == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
