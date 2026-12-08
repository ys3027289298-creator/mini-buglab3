#!/bin/sh
# 旧调用方迁移证据：
#  - 旧调用方源码原样编译到旧实现，得到旧语义下的成功计数；
#  - 同一份调用方源码，仅把返回值的读取改为 stats.ok（这是本次契约变更的
#    全部迁移成本），用新实现编译，两者必须相等。
set -eu
BASE=${1:?usage: legacy_caller.sh <baseline-dir>}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/results
mkdir -p "$OUT"

( cd "$BASE" && cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g \
    -c src/fdleak.c -o /tmp/legacy_old_fdleak.o )
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$BASE/include" -g \
   "$ROOT/tools/legacy_caller_probe.c" /tmp/legacy_old_fdleak.o -o /tmp/legacy_old
/tmp/legacy_old > "$OUT/legacy_caller.old.txt"

( cd "$ROOT" && make MODE=plain all >/dev/null 2>&1 )
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -DNEW_API -g \
   "$ROOT/tools/legacy_caller_probe.c" "$ROOT/build/plain/fdleak.o" "$ROOT/build/plain/fdlife.o" \
   -lpthread -o /tmp/legacy_new
/tmp/legacy_new > "$OUT/legacy_caller.new.txt"

python3 -I "$ROOT/tools/cmp_legacy.py" \
   "$OUT/legacy_caller.old.txt" "$OUT/legacy_caller.new.txt" | tee "$OUT/legacy_caller.summary.txt"
