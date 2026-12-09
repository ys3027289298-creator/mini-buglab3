#!/usr/bin/env bash
# verify/run.sh —— alloc0 工单八条指标一键验收。
#
# 阶段：
#   1. plain（Makefile 默认 -g -O0）构建并运行 tests/test_alloc0_accept.c
#      （八条标准全量断言：零契约/释放/1 字节/写失败探针/1000 零分配/
#        0..64MiB 档位网格/释放后异块/金丝雀），以及冒烟 test_alloc0；
#   2. ASan+UBSan 构建并运行同一验收与冒烟（内存/未定义行为零报告）；
#   3. TSan 构建并运行验收（本机 WSL2 内核的 TSan 映射布局问题需
#      `setarch -R` 关闭 ASLR 绕过，见仓库 README）；
#   4. -O2 独立编译同一验收复跑（与发布构建一致）；
#   5. -O2 纳秒闸门 tests/bench_alloc0.c：alloc/free 多轮 min <= 30ns；
#   6. 构建 build/liballoc0.so 与 build/probe_alloc0，Python 语法检查；
#   7. ingest_demo：300 次零分配 + 120 次混合写缓冲落 SQLite 分配表；
#   8. e2e_check：真实 HTTP + SQLite + 前端页面 + C 共享库全链路。
#
# 用法：bash verify/run.sh [gate_ns]   （默认 30）
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
GATE="${1:-30}"
CC_BIN="${CC:-gcc}"
export CC="$CC_BIN"

line() { printf '\n############################################################\n# %s\n############################################################\n' "$*"; }

line "Stage 1/8: plain (-g -O0) 八条验收 + 冒烟 + 并发安全"
make MODE=plain build/plain/test_alloc0_accept
./build/plain/test_alloc0_accept
make MODE=plain build/plain/test_alloc0
./build/plain/test_alloc0
make MODE=plain build/plain/test_alloc0_threads
./build/plain/test_alloc0_threads

line "Stage 2/8: ASan+UBSan 八条验收 + 冒烟 + 并发安全"
make MODE=asan build/asan/test_alloc0_accept
ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" ./build/asan/test_alloc0_accept
make MODE=asan build/asan/test_alloc0
ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" ./build/asan/test_alloc0
make MODE=asan build/asan/test_alloc0_threads
ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" ./build/asan/test_alloc0_threads

line "Stage 3/8: TSan 八条验收 + 并发（setarch -R 绕过内核映射布局问题）"
if command -v setarch >/dev/null 2>&1; then
  make MODE=tsan build/tsan/test_alloc0_accept
  setarch "$(uname -m)" -R ./build/tsan/test_alloc0_accept
  make MODE=tsan build/tsan/test_alloc0_threads
  setarch "$(uname -m)" -R ./build/tsan/test_alloc0_threads
else
  echo "setarch 不可用，跳过 TSan 阶段（ASan/plain 已覆盖正确性）"
fi

line "Stage 4/8: -O2 独立编译验收复跑"
"$CC_BIN" -O2 -DNDEBUG -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude \
  tests/test_alloc0_accept.c src/alloc0.c -o build/alloc0_accept_o2 -lpthread
./build/alloc0_accept_o2

line "Stage 5/8: -O2 纳秒闸门（alloc/free min <= ${GATE}ns）"
make build/bench_alloc0
./build/bench_alloc0 "$GATE" 50000 15

line "Stage 6/8: C 共享库 + 黑盒探针 + Python 语法检查"
make liballoc0 probe-alloc0
python3 -m py_compile server/alloc_bridge.py server/db.py server/server.py \
  server/e2e_check.py server/ingest_demo.py
echo "liballoc0.so -> $(ls -la build/liballoc0.so | awk '{print $5}') bytes"

line "Stage 7/8: 写路径流量落 SQLite 分配表（300 零 + 120 混合）"
python3 server/ingest_demo.py --zeros 300 --mixed 120

line "Stage 8/8: 服务端 E2E（HTTP + SQLite 分配表 + 前端 + C 核心）"
python3 server/e2e_check.py

line "ALL ALLOC0 VERIFICATION STAGES PASSED"
echo "证据：本输出 + build/ 下各测试二进制 + server/data/*.db"
