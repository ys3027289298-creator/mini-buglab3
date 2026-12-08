#!/bin/sh
# 用旧实现的 fdleak 对象编译探针（旧接口）。
set -eu
BASE=${1:?usage}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT/tools/api_probe.c
( cd "$BASE" && cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -MMD \
    -c src/fdleak.c -o /tmp/api_probe_old_fdleak.o )
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$BASE/include" -g \
   "$SRC" /tmp/api_probe_old_fdleak.o -o /tmp/api_probe_old
/tmp/api_probe_old
