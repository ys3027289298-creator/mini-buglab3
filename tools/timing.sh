#!/bin/sh
# 编 4：耗时证据，两个口径分开记。
#   A. 生命周期纯开销：每文件增量（vs 原生 open/read/close），受控、稳定。
#   B. 一万文件批读端到端：旧/新各跑，重复多次取中位，记录 P99。
set -eu
BASE=${1:?usage: timing.sh <baseline-dir> <outfile>}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUTFILE=${2:?}
BENCHDIR=/tmp/buglab_bench
LIFEDIR=/tmp/buglab_life
mkdir -p "$BENCHDIR" "$LIFEDIR"

# ---- A: 生命周期开销 ----
cc -O2 -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" \
   "$ROOT/tools/bench_lifecycle.c" "$ROOT/src/fdlife.c" -lpthread -o /tmp/bench_life
/tmp/bench_life "$LIFEDIR" > /tmp/life.out
cat /tmp/life.out > "$OUTFILE"

# ---- B: 端到端批读，旧/新各 3 轮取中位 ----
( cd "$BASE" && cc -O2 -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude \
    -c src/fdleak.c -o /tmp/timing_old_fdleak.o )
cc -O2 -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$BASE/include" \
   "$ROOT/tools/bench_timing.c" /tmp/timing_old_fdleak.o -o /tmp/timing_old
( cd "$ROOT" && make MODE=plain all >/dev/null 2>&1 )
cc -O2 -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -DNEW_API \
   "$ROOT/tools/bench_timing.c" "$ROOT/build/plain/fdleak.o" "$ROOT/build/plain/fdlife.o" \
   -lpthread -o /tmp/timing_new

{
echo ""
echo "# B. 端到端一万文件批读（各 3 轮，取 P99 中位）"
} >> "$OUTFILE"
: > /tmp/old_p99s; : > /tmp/new_p99s
for r in 1 2 3; do
    /tmp/timing_old "$BENCHDIR" | grep 'p50=' | sed -E 's/.*p99=([0-9.]+)ms.*/\1/' >> /tmp/old_p99s
    /tmp/timing_new "$BENCHDIR" | grep 'p50=' | sed -E 's/.*p99=([0-9.]+)ms.*/\1/' >> /tmp/new_p99s
done
old_p99=$(sort -n /tmp/old_p99s | sed -n '2p')
new_p99=$(sort -n /tmp/new_p99s | sed -n '2p')
{
echo "old_p99_ms(med3)=$old_p99 new_p99_ms(med3)=$new_p99"
echo "criterion: new_p99 <= 45ms : $(awk -v p="$new_p99" 'BEGIN{print (p<=45)?"PASS":"FAIL"}')"
} >> "$OUTFILE"
cat "$OUTFILE"
