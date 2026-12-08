#!/usr/bin/env python3
"""旧调用方探针的等价断言：旧实现的返回值 == 新实现的 stats.ok。"""
import sys

def load(path):
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line.startswith("caller_probe:"):
                parts = dict(p.split("=") for p in line.split()[1:])
                return int(parts["ok"])
    raise SystemExit(f"no caller_probe line in {path}")

old_ok = load(sys.argv[1])
new_ok = load(sys.argv[2])
if old_ok != new_ok:
    print(f"legacy_caller: DIFF old_ok={old_ok} new_ok={new_ok}")
    sys.exit(1)
print(f"legacy_caller: IDENTICAL success_count={old_ok}")
