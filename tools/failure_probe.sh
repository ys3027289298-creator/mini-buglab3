#!/bin/sh
# 失败路径两类输入，各跑一遍：
#   A 打不开（路径不存在）
#   B 读不了（目录，open 成功 read 失败）
# 每类都检查：成功计数、失败分类（新接口）、以及描述符是否回到起点。
set -eu
BASE=${1:?usage: failure_probe.sh <baseline-dir> <outfile>}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUTFILE=${2:?usage}

SRC=$ROOT/tools/failure_probe.c
( cd "$BASE" && cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g \
    -c src/fdleak.c -o /tmp/failure_old_fdleak.o )
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$BASE/include" -g \
   "$SRC" /tmp/failure_old_fdleak.o -o /tmp/failure_old

( cd "$ROOT" && make MODE=plain all >/dev/null 2>&1 )
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -DNEW_API -g \
   "$SRC" "$ROOT/build/plain/fdleak.o" "$ROOT/build/plain/fdlife.o" -lpthread -o /tmp/failure_new

{
echo "=== 旧实现 / A 打不开 ==="; /tmp/failure_old open_fail
echo "=== 新实现 / A 打不开 ==="; /tmp/failure_new open_fail
echo "=== 旧实现 / B 读不了 ==="; /tmp/failure_old read_fail
echo "=== 新实现 / B 读不了 ==="; /tmp/failure_new read_fail
} > "$OUTFILE"
cat "$OUTFILE"
