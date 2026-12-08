#!/usr/bin/env python3
"""新旧探针输出的等价比较。

比较规则：
  - CORE 行逐行完全相同（成功计数、read_head 返回码、内容、顺序）。
  - CONTRACT 行是新接口的返回值约定，不比较，单独落到 results/contract.split.txt。
"""
import re
import sys

core_re = re.compile(r"^CORE\b")


def load(path):
    core, contract = [], []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if core_re.match(line):
                core.append(line)
            elif line.startswith("CONTRACT"):
                contract.append(line)
    return core, contract


old_core, _ = load(sys.argv[1])
new_core, new_contract = load(sys.argv[2])

if old_core != new_core:
    import difflib
    diff = "\n".join(difflib.unified_diff(old_core, new_core, "old", "new", lineterm=""))
    print("CORE: DIFF\n" + diff)
    sys.exit(1)

with open(sys.argv[3], "w", encoding="utf-8") as f:
    for line in new_contract:
        f.write(line + "\n")
print(f"CORE: IDENTICAL lines={len(old_core)}")
print(f"CONTRACT: {len(new_contract)} lines -> {sys.argv[3]}")
