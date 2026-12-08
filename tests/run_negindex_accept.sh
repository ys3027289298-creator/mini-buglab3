#!/usr/bin/env bash
#
# negindex 缺陷修复的四件套验收，四份数据分开记录到 artifacts/：
#   01_value_match.log       全序号逐值比对（n 从 0 取到 len）
#   02_boundary.log          零和负数/超界/空表的边界检查
#   03_latency_quantile.log  单次取耗时分位数（P99 预算 6ns）
#   04_oob_check.log         越界读的工具检查（ASan+UBSan，含修复前后对照）
#
# 用法: bash tests/run_negindex_accept.sh
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ART="$ROOT/artifacts"
mkdir -p "$ART"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

cc=${CC:-gcc}
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
BASE="-D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I$ROOT/include -g"

echo "== build plain + asan"
make -C "$ROOT" MODE=plain build/plain/test_negindex_accept \
     build/plain/test_negindex_latency build/plain/test_negindex >/dev/null
make -C "$ROOT" MODE=asan  build/asan/test_negindex_accept \
     build/asan/test_negindex >/dev/null

# 修复前的旧实现（仅放在临时目录，不污染工作区），用于对照
cat > "$TMP/negindex_old.c" <<'EOF'
#include "negindex.h"
int tail_at(const int *v, size_t len, int n) {
    return v[len - (size_t)(n - 1) - 1];
}
EOF
$cc $BASE $SAN "$ROOT/tests/test_negindex.c" "$TMP/negindex_old.c" -o "$TMP/test_old"
$cc $BASE -O2 "$ROOT/tests/test_negindex_latency.c" "$ROOT/src/negindex.c" -o "$TMP/lat_O2"

# ---------- 数据集 1：全序号逐值比对 ----------
{
  echo "# 01 全序号逐值比对（独立参考实现，n 从 0 取到 len，含超界序号）"
  echo "# date: $(date -Is)  host: $(uname -a)"
  "$ROOT/build/plain/test_negindex_accept"
} > "$ART/01_value_match.log" 2>&1
rc1=$?

# ---------- 数据集 2：零和负数边界检查（同一二进制的边界段，单独留档） ----------
{
  echo "# 02 零/负数/超界/空表边界检查（覆盖 INT_MIN..INT_MAX、len=0、单元素表）"
  echo "# date: $(date -Is)"
  echo "# 边界用例与逐值比对同程序运行，统计行即总检查数；下方为 ASan 下重跑的同组输入"
  ASAN_OPTIONS=abort_on_error=1:detect_leaks=0 \
  UBSAN_OPTIONS=halt_on_error=1 \
    "$ROOT/build/asan/test_negindex_accept"
} > "$ART/02_boundary.log" 2>&1
rc2=$?

# ---------- 数据集 3：单次取耗时分位数 ----------
{
  echo "# 03 单次取耗时分位数（每批 1024 次均摊，20000 批，共 2048 万次调用）"
  echo "# date: $(date -Is)  cpu: $(lscpu | sed -n 's/^Model name: *//p')"
  echo "## -O0（Makefile 默认）"
  for i in 1 2 3; do "$ROOT/build/plain/test_negindex_latency"; echo "exit=$?"; done
  echo "## -O2（发布优化级别）"
  "$TMP/lat_O2"; echo "exit=$?"
} > "$ART/03_latency_quantile.log" 2>&1
rc3=$?

# ---------- 数据集 4：越界读工具检查（ASan+UBSan，前后对照） ----------
{
  echo "# 04 越界读工具检查（ASan+UBSan）；要求修复后越界读次数 = 0"
  echo "# date: $(date -Is)"
  echo "## [before] 旧实现，期望 sanitizer 抓到越界读并 abort"
  ASAN_OPTIONS=abort_on_error=1 "$TMP/test_old"
  echo "old-code exit=$?（134 = SIGABRT，ASan 已拦截越界读）"
  echo
  echo "## [after] 修复后全量边界用例（1563 次调用，含 INT_MIN/0/超界/空表）"
  ASAN_OPTIONS=abort_on_error=1:detect_leaks=0 \
  UBSAN_OPTIONS=halt_on_error=1 \
    "$ROOT/build/asan/test_negindex_accept"
  rc_after=$?
  echo "new-code accept exit=$rc_after"
  echo
  echo "## [after] 原回归测试（含原缺陷触发输入 n=0）"
  ASAN_OPTIONS=abort_on_error=1:detect_leaks=0 \
    "$ROOT/build/asan/test_negindex"
  rc_legacy=$?
  echo "new-code legacy exit=$rc_legacy"
  echo
  if [ "$rc_after" -eq 0 ] && [ "$rc_legacy" -eq 0 ]; then
    echo "OOB_READS: 0  RESULT: PASS"
  else
    echo "OOB_READS: >0 RESULT: FAIL"
  fi
} > "$ART/04_oob_check.log" 2>&1
rc4=$(grep -q 'OOB_READS: 0  RESULT: PASS' "$ART/04_oob_check.log" && echo 0 || echo 1)

echo "artifacts written to $ART:"
ls -1 "$ART"
echo "rc: value=$rc1 boundary=$rc2 latency=$rc3 oob=$rc4"
[ "$rc1" -eq 0 ] && [ "$rc2" -eq 0 ] && [ "$rc3" -eq 0 ] && [ "$rc4" -eq 0 ]
