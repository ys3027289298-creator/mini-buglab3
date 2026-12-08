#!/usr/bin/env bash
# 留存“修复前”证据：从基线提交 HEAD(1d8eef6) 取出原始 sprintf2 实现，
# 用任务中的原始复现输入（43 字节行写进 8 字节栈缓冲）编译运行。
# 预期：plain 构建触发 glibc 栈金丝雀中止；ASan 构建报告 stack-buffer-overflow。
# 本脚本只收集证据，不以旧程序的崩溃退出码作为失败。
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/artifacts/acceptance"
BLD="$ROOT/build/baseline"
mkdir -p "$OUT" "$BLD"

git -C "$ROOT" show HEAD:src/sprintf2.c   > "$BLD/sprintf2_orig.c"
git -C "$ROOT" show HEAD:include/sprintf2.h > "$BLD/sprintf2.h"

cat > "$BLD/baseline_driver.c" <<'EOF'
#include <stdio.h>
#include "sprintf2.h"
int main(void) {
    setbuf(stdout, NULL);
    /* 与 tasks/test_sprintf2.c 原始版本相同的复现输入 */
    row_t r = {42, "a_reasonably_long_name_for_testing", 3.14159};
    char small[8];
    int n = row_format(&r, small, sizeof small); /* 旧实现忽略 cap -> 写穿 */
    printf("baseline: returned=%d cap=8 out='%s'\n", n, small);
    return 0;
}
EOF

LOG="$OUT/baseline_overflow.log"
{
  echo "### baseline src/sprintf2.c @ $(git -C "$ROOT" rev-parse --short HEAD)"
  git -C "$ROOT" show HEAD:src/sprintf2.c
  echo
  echo "### plain build + run（预期 stack smashing / Aborted）"
  gcc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$BLD" -g \
      "$BLD/baseline_driver.c" "$BLD/sprintf2_orig.c" -o "$BLD/baseline_plain" 2>&1
  "$BLD/baseline_plain" 2>&1
  echo "plain_exit=$?"
  echo
  echo "### ASan+UBSan build + run（预期 stack-buffer-overflow）"
  gcc -D_POSIX_C_SOURCE=200809L -std=c11 -I"$BLD" -g -O1 \
      -fsanitize=address,undefined -fno-omit-frame-pointer \
      "$BLD/baseline_driver.c" "$BLD/sprintf2_orig.c" -o "$BLD/baseline_asan" 2>&1
  "$BLD/baseline_asan" 2>&1
  echo "asan_exit=$?"
} > "$LOG" 2>&1

if grep -qE 'stack smashing detected|stack-buffer-overflow' "$LOG"; then
  echo "baseline overflow evidence captured -> $LOG"
else
  echo "WARNING: overflow signature not found in $LOG (see log)"
fi
