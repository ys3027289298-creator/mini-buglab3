#!/bin/sh
# 构建运维组件（不进 Makefile 的 tests 目标，避免链接进每个用例）。
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build/ops
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -Iops -O2 \
   ops/fd_opsd.c ops/fd_ops_api.c src/fdlife.c -lpthread -o build/ops/fd_opsd
cc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -Iops -O2 \
   ops/test/test_ops_api.c ops/fd_ops_api.c src/fdlife.c -lpthread -o build/ops/test_ops_api
echo "built: build/ops/fd_opsd build/ops/test_ops_api"
