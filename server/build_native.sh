#!/usr/bin/env bash
# 把 dupclose 代际描述符表编成位置无关共享库，供 server/fd_server.py 经 ctypes 调用。
# 核心实现只有一份（src/dupclose.c），C 验收测试与服务端共用同一套代码。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

${CC:-gcc} -O2 -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L \
    -Iinclude -fPIC -shared src/dupclose.c -o server/libdupclose.so

echo "built $ROOT/server/libdupclose.so"
