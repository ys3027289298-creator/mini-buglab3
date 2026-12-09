#!/usr/bin/env bash
#
# acceptance/run.sh —— reentrant 模块八条验收标准的一键验证
#
# 在仓库根目录或任意目录执行：  bash acceptance/run.sh
# 可调规模（环境变量）：
#   R5_N=10000000      R5 每线程调用次数（题面要求 1000 万）
#   TIER_N=20000       R6 每个线程档每线程次数
#   SOAK_SECONDS=180   R7 浸泡时长；题面完整口径用 SOAK_SECONDS=3600
#   NEG_N=2000000      负对照每线程次数
#   CC=gcc             编译器
#
# 产物：artifacts/acceptance/*.log 与 summary.txt
# 退出码：0 表示所有正向验收通过且负对照确实复现了旧缺陷。
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT="$ROOT/artifacts/acceptance"
BUILD="$SCRIPT_DIR/build"
CC="${CC:-gcc}"

R5_N="${R5_N:-10000000}"
TIER_N="${TIER_N:-20000}"
SOAK_SECONDS="${SOAK_SECONDS:-180}"
NEG_N="${NEG_N:-2000000}"

mkdir -p "$OUT" "$BUILD"

# 与根 Makefile 的 BASE 保持一致：-std=c11 -Wall -Wextra -Iinclude -g，
# 且【不加 -O】——即项目 make 的默认构建（-O0），60ns 门限在这一严格口径下判定。
BASE_FLAGS=(-D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -g)
LIBS=(-lpthread)

ACC_O0="$BUILD/acc_o0"
ACC_O2="$BUILD/acc_o2"
NEG="$BUILD/buggy_repro"

echo "[build] $CC 验收程序（项目默认 -O0 -g 口径）"
"$CC" "${BASE_FLAGS[@]}" "$SCRIPT_DIR/reentrant_accept.c" "$ROOT/src/reentrant.c" \
    "${LIBS[@]}" -o "$ACC_O0"
echo "[build] $CC 验收程序（-O2 口径，仅作性能旁证）"
"$CC" -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -O2 \
    "$SCRIPT_DIR/reentrant_accept.c" "$ROOT/src/reentrant.c" \
    "${LIBS[@]}" -o "$ACC_O2"
echo "[build] 负对照（修复前实现）"
"$CC" -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -O2 \
    "$SCRIPT_DIR/negctrl/buggy_repro.c" "${LIBS[@]}" -o "$NEG"

# run_stage <日志名> <期望关键字(默认 ACCEPTANCE PASS)> <命令...>
declare -a STAGE_STATUS=()
run_stage() {
    local name="$1"; local expect="$2"; shift 2
    local log="$OUT/$name.log"
    echo "[run] $name -> $log"
    "$@" >"$log" 2>&1
    local code=$?
    local ok=1
    if [ "$code" -ne 0 ]; then ok=0; fi
    if [ -n "$expect" ] && ! grep -qF "$expect" "$log"; then ok=0; fi
    if [ "$ok" -eq 1 ]; then
        STAGE_STATUS+=("PASS $name (exit=$code)")
        echo "    -> PASS ($name)"
    else
        STAGE_STATUS+=("FAIL $name (exit=$code, expect=$expect)")
        echo "    -> FAIL ($name)，见 $log"
    fi
    return 0
}

run_stage 01_quick          "ACCEPTANCE PASS" "$ACC_O0" quick
run_stage 02_r5_2x10m       "ACCEPTANCE PASS" "$ACC_O0" stress "$R5_N"
run_stage 03_r6_tiers_2_64  "ACCEPTANCE PASS" "$ACC_O0" tiers "$TIER_N"
run_stage 04_r8_depth_1_16  "ACCEPTANCE PASS" "$ACC_O0" depth
run_stage 05_latency_o2     "ACCEPTANCE PASS" "$ACC_O2" latency 3000000
run_stage 06_r7_soak        "ACCEPTANCE PASS" "$ACC_O0" soak "$SOAK_SECONDS" 2
run_stage 07_negctrl        "BUG REPRODUCED"  "$NEG" "$NEG_N"

# 负对照还要确认确实撞到了不一致（关键字之外再做数值门限）。
NEG_BAD="$(grep -oE 'mismatches=[0-9]+' "$OUT/07_negctrl.log" | head -1 | cut -d= -f2 || echo 0)"
if [ "${NEG_BAD:-0}" -gt 0 ] 2>/dev/null; then
    STAGE_STATUS+=("PASS negctrl-detection (mismatches=$NEG_BAD > 0)")
else
    STAGE_STATUS+=("FAIL negctrl-detection (mismatches=$NEG_BAD)")
fi

{
    echo "reentrant acceptance summary — $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "root=$ROOT"
    echo "cc=$($CC --version | head -1)"
    echo "flags_o0=${BASE_FLAGS[*]} (no -O)"
    echo "R5_N=$R5_N TIER_N=$TIER_N SOAK_SECONDS=$SOAK_SECONDS NEG_N=$NEG_N"
    echo
    for s in "${STAGE_STATUS[@]}"; do echo "$s"; done
    echo
    echo "---- 关键指标摘录 ----"
    grep -HE '均值|rdtsc|SUMMARY|R5:|R6 汇总|soak 汇总|negctrl SUMMARY|REPRODUCED' \
        "$OUT"/0*.log 2>/dev/null || true
} | tee "$OUT/summary.txt"

if printf '%s\n' "${STAGE_STATUS[@]}" | grep -q '^FAIL'; then
    echo "ACCEPTANCE RUN: 存在失败阶段，详见 $OUT"
    exit 1
fi
echo "ACCEPTANCE RUN: 全部阶段通过（含负对照复现），证据在 $OUT"
