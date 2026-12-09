#!/usr/bin/env bash
# ptrmove 指针偏移（步数 × 元素宽度）—— 工单八条验收一键验证。
#
# 阶段：
#   1. ASan+UBSan 构建并运行 tests/test_ptrmove.c（八条标准的全量断言：
#      宽度 1..32 × 步数 0..1,000,000 全量公式网格、零步、起点不变性、
#      4096 步 × 32 宽度逐字节读回、每宽度连续 100 万步、溢出/越界防护）；
#      另以 -O2 编译同一验收测试快速复跑一遍；
#   2. -O2 构建并运行 tests/bench_ptrmove.c（单次移动 <= 5ns 闸门）；
#   3. 构建 build/libptrmove.so 并做 Python 语法检查；
#   4. 运行 server/e2e_check.py（真实 HTTP + SQLite 偏移表 + 前端页面 +
#      C 共享库贯通：标志性 12/3、全宽度分档、百万步、越界留痕、DB 核对）。
#
# 用法：bash scripts/verify_ptrmove.sh
#   MODE=tsan 可把 Stage 1 的 sanitizer 换成 TSan（本模块无共享状态，亦可）。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
MODE="${MODE:-asan}"
export MODE

echo "############################################################"
echo "# Stage 1/4: 验收测试（${MODE}，八条标准全量断言）"
echo "############################################################"
make "build/${MODE}/test_ptrmove"
"./build/${MODE}/test_ptrmove"

echo "############################################################"
echo "# Stage 1b/4: 同一验收测试 -O2 优化复跑"
echo "############################################################"
gcc -O2 -DNDEBUG -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude \
    tests/test_ptrmove.c src/ptrmove.c -o build/ptrmove_accept_o2
./build/ptrmove_accept_o2

echo "############################################################"
echo "# Stage 2/4: -O2 纳秒闸门（单次移动 <= 5ns）"
echo "############################################################"
make bench-ptrmove

echo "############################################################"
echo "# Stage 3/4: C 共享库 + Python 语法检查"
echo "############################################################"
make libptrmove
python3 -m py_compile server/dataset.py server/ptrmove_bridge.py \
    server/server.py server/e2e_check.py server/ingest_demo.py
echo "libptrmove.so -> $(ls -la build/libptrmove.so | awk '{print $5}') bytes"

echo "############################################################"
echo "# Stage 4/4: 服务端 E2E（HTTP + SQLite 偏移表 + 前端 + C 核心）"
echo "############################################################"
python3 server/e2e_check.py

echo "############################################################"
echo "# ALL PTRMOVE VERIFICATION STAGES PASSED"
echo "############################################################"
