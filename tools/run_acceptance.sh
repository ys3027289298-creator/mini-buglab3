#!/bin/sh
# 验收数据生成。四份数据分开落盘：
#   results/n1_equiv.txt           1. 读配置等价测试（套件 + 接口 + 旧调用方）
#   results/n2_failure_*.txt       2. 失败路径两类输入各跑一遍（打不开 / 读不了）
#   results/n3_fd_curve.csv        3. 批读十万次描述符数曲线（旧/新并存）
#   results/n4_timing.txt          4. 批读一万个文件耗时对比（旧/新并存）
set -eu
BASE=${1:?usage: run_acceptance.sh <baseline-dir>}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/results
mkdir -p "$OUT"
BENCHDIR=/tmp/buglab_bench
CURVEDIR=/tmp/buglab_curve
mkdir -p "$BENCHDIR" "$CURVEDIR"

FAIL=0

echo "== 1. 读配置等价测试 =="
: > "$OUT/n1_equiv.txt"
sh "$ROOT/tools/equiv.sh" "$BASE" >> "$OUT/n1_equiv.txt" 2>&1 || FAIL=1
sh "$ROOT/tools/equiv_api.sh" "$BASE" >> "$OUT/n1_equiv.txt" 2>&1 || FAIL=1
sh "$ROOT/tools/legacy_caller.sh" "$BASE" >> "$OUT/n1_equiv.txt" 2>&1 || FAIL=1
# 失败行也会触发 set -e 的短路；逐条判定并明确写进汇总
if grep -q "DIFF" "$OUT/n1_equiv.txt"; then FAIL=1; echo "n1: DIFF" >> "$OUT/n1_equiv.txt"; fi
cat "$OUT/n1_equiv.txt"

echo "== 2. 失败路径两类输入 =="
# 两类输入各自单独编译成独立探针，彼此不依赖
sh "$ROOT/tools/failure_probe.sh" "$BASE" "$OUT/n2_failure.txt" || FAIL=1
cat "$OUT/n2_failure.txt"

echo "== 3. 十万次批读描述符曲线 =="
sh "$ROOT/tools/curve.sh" "$BASE" "$OUT/n3_fd_curve.csv" "$OUT/n3_fd_curve.summary.txt" || FAIL=1
cat "$OUT/n3_fd_curve.summary.txt"

echo "== 4. 一万文件批读耗时 =="
sh "$ROOT/tools/timing.sh" "$BASE" "$OUT/n4_timing.txt" || FAIL=1
cat "$OUT/n4_timing.txt"

exit $FAIL
