#!/bin/sh
# 用新实现的 fdleak + fdlife 对象编译探针（新接口）。
# 显式重建 plain 下这两个对象，避免增量 make 命中其他 MODE 而不重建。
set -eu
ROOT=${1:?usage}
mkdir -p "$ROOT/build/plain"
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -g \
   -c "$ROOT/src/fdleak.c" -o "$ROOT/build/plain/fdleak.o"
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -g \
   -c "$ROOT/src/fdlife.c" -o "$ROOT/build/plain/fdlife.o"
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -DNEW_API -g \
   "$ROOT/tools/api_probe.c" "$ROOT/build/plain/fdleak.o" "$ROOT/build/plain/fdlife.o" \
   -lpthread -o /tmp/api_probe_new
/tmp/api_probe_new
