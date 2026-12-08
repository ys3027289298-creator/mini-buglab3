#!/usr/bin/env bash
# 四份验收数据分开测量：每个子命令是独立进程，各自写一个数据集文件。
set -euo pipefail
cd "$(dirname "$0")/.."

MODE=${MODE:-plain}
BENCH="build/${MODE}/test_cfgbench"
mkdir -p artifacts/measure

if [ ! -x "$BENCH" ]; then
  make MODE="$MODE" "build/${MODE}/test_cfgbench"
fi

export MEASURE_DIR=artifacts/measure
export BENCH_LATENCY_N=${BENCH_LATENCY_N:-500}
export BENCH_THREADS=${BENCH_THREADS:-16}
export BENCH_ITERS=${BENCH_ITERS:-100}

for c in mixed graph wait latency; do
  echo "===== 数据集测量: $c (独立进程) ====="
  timeout 300 "$BENCH" "$c"
done

echo "===== 源码层级契约静态扫描 ====="
python3 tools/check_hierarchy.py

echo "===== 汇总 ====="
python3 tools/report.py
