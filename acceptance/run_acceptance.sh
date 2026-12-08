#!/usr/bin/env bash
# 四份验收结果：分开构建、分开运行、分开落盘。
#   R1 真实样本完整性   -> artifacts/acceptance/r1_integrity.log
#   R2 超长截断检查     -> artifacts/acceptance/r2_truncation.log (+ ASan 复核)
#   R3 返回值逐条比对   -> artifacts/acceptance/r3_return_codes.log
#   R4 单次格式分位数   -> artifacts/acceptance/r4_p99.log (-g 官方构建) + r4_p99_o2.log
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ACC="$ROOT/acceptance"
OUT="$ROOT/artifacts/acceptance"
BUILD="$ACC/build"
SAMPLES="$ACC/samples/real_rows.tsv"
CC="${CC:-gcc}"
BASE_FLAGS="-D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I$ROOT/include"

mkdir -p "$OUT" "$BUILD"
rm -f "$OUT"/r1_integrity.log "$OUT"/r2_truncation*.log \
      "$OUT"/r3_return_codes.log "$OUT"/r4_p99*.log "$OUT"/results.json "$OUT"/summary.md

rc_total=0

# build <输出名> <驱动源文件> [编译标志...]
build() {
  local bin="$1" src="$2"; shift 2
  echo "[build] $bin <- $src $*"
  # shellcheck disable=SC2086
  "$CC" $BASE_FLAGS "$@" "$ACC/$src" "$ROOT/src/sprintf2.c" -lm -o "$BUILD/$bin"
  local rc=$?
  if [ $rc -ne 0 ]; then
    echo "BUILD FAILED: $bin (rc=$rc)" | tee "$OUT/$bin.build.log"
    rc_total=1
  fi
}

echo "=== 编译四份验收驱动 ==="
build r1_integrity          r1_integrity.c            -g
build r2_truncation         r2_truncation.c           -g
build r2_truncation_asan    r2_truncation.c           -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
build r3_return_codes       r3_return_codes.c         -g
build r4_p99                r4_p99.c                  -g
build r4_p99_o2             r4_p99.c                  -O2

if [ -x "$BUILD/r1_integrity" ]; then
  echo "=== R1 真实样本完整性 ==="
  "$BUILD/r1_integrity" "$SAMPLES" > "$OUT/r1_integrity.log" 2>&1
  echo "R1 exit=$? -> $OUT/r1_integrity.log"
fi

if [ -x "$BUILD/r2_truncation" ]; then
  echo "=== R2 超长样本截断检查 ==="
  "$BUILD/r2_truncation" > "$OUT/r2_truncation.log" 2>&1
  echo "R2 exit=$? -> $OUT/r2_truncation.log"
fi

if [ -x "$BUILD/r2_truncation_asan" ]; then
  echo "=== R2 ASan+UBSan 复核 ==="
  "$BUILD/r2_truncation_asan" > "$OUT/r2_truncation_asan.log" 2>&1
  echo "R2-asan exit=$? -> $OUT/r2_truncation_asan.log"
fi

if [ -x "$BUILD/r3_return_codes" ]; then
  echo "=== R3 返回值逐条比对 ==="
  "$BUILD/r3_return_codes" "$SAMPLES" > "$OUT/r3_return_codes.log" 2>&1
  echo "R3 exit=$? -> $OUT/r3_return_codes.log"
fi

if [ -x "$BUILD/r4_p99" ]; then
  echo "=== R4 分位数（-g 官方构建，2,000,000 次） ==="
  ( cd "$ROOT" && "$BUILD/r4_p99" 2000000 256 ) > "$OUT/r4_p99.log" 2>&1
  echo "R4(-g) exit=$? -> $OUT/r4_p99.log"
fi

if [ -x "$BUILD/r4_p99_o2" ]; then
  echo "=== R4 分位数（-O2 对照，2,000,000 次） ==="
  ( cd "$ROOT" && "$BUILD/r4_p99_o2" 2000000 256 ) > "$OUT/r4_p99_o2.log" 2>&1
  echo "R4(-O2) exit=$? -> $OUT/r4_p99_o2.log"
fi

echo "=== 汇总 ==="
python3 -I "$ACC/summarize.py" "$OUT"
sum_rc=$?
[ $sum_rc -ne 0 ] && rc_total=1

echo
echo "验收报告: $OUT/summary.md"
exit $rc_total
