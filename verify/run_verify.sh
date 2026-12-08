#!/usr/bin/env bash
# =============================================================================
# verify/run_verify.sh —— dangling 容器重做的四项验收，一键复现
#
# 四份结果分开量，各自产出 artifacts/r<N>_*.{json,txt}：
#   R1 释放后读的返回检查（HF/LF 两驱动 + ASan/UBSan/TSan + HEAD 对照证据）
#   R2 未释放时内容与 HEAD 原始实现逐字节比对（27 用例）
#   R3 单次读 box_get 的 P99（-O0 项目默认档 + -O2 档，阈值 25ns）
#   R4 释放/读日志顺序审计（JSONL 状态机回放 + 与实测计数对账）
# 另生成 artifacts/REPORT.md 与 artifacts/run.log。
#
# 用法: bash verify/run_verify.sh
# 退出码: 四项验收全部 PASS 为 0，否则为 1。
# =============================================================================
set -u
# 所有输出同时写入 artifacts/run.log
exec > >(tee "$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/artifacts/run.log") 2>&1

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VER="$ROOT/verify"
ART="$ROOT/artifacts"
RAW="$ART/raw"
LOGD="$ART/logs"
B="$VER/build"
REF_SHA="1d8eef6da641847e22ccd01c2ced2c4db9af30d1"  # 缺陷基线提交
CC="${CC:-gcc}"
PY="python3 -I"

mkdir -p "$B" "$RAW" "$LOGD"
STATUS="$RAW/step_status.tsv"
: > "$STATUS"

# run_step <名称> <命令...>：合并 stdout/stderr 到 raw/<名称>.log，
# 记录退出码到 step_status.tsv；不因非零退出中断（ref/asan 对照预期非零）。
run_step() {
    local name="$1"; shift
    local log="$RAW/$name.log"
    echo ""
    echo "----------------------------------------------------------------------"
    echo "STEP $name : $*"
    echo "----------------------------------------------------------------------"
    "$@" >"$log" 2>&1
    local rc=$?
    printf '%s\t%s\t%s\n' "$name" "$rc" "$log" >> "$STATUS"
    echo "-> exit=$rc  (full log: artifacts/raw/$name.log)"
    # 把关键输出回显到总日志，方便直接阅读
    sed -n '1,40p' "$log" | sed 's/^/   | /'
    return 0
}

# build_step <名称> <命令...>：编译失败即中止（构建问题必须修）。
build_step() {
    local name="$1"; shift
    local log="$RAW/build_$name.log"
    echo ""
    echo "BUILD $name : $*"
    "$@" >"$log" 2>&1
    local rc=$?
    if [ "$rc" -ne 0 ]; then
        echo "BUILD FAILED ($name, rc=$rc):"
        cat "$log"
        exit 1
    fi
    tail -3 "$log" | sed 's/^/   | /'
}

echo "######################################################################"
echo "# dangling 容器验收运行  $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo "# ROOT=$ROOT"
echo "# CC=$CC  PY=$PY"
echo "######################################################################"

{
    echo "date_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "root=$ROOT"
    uname -a
    "$CC" --version | head -1
    echo "cpus=$(nproc)"
    grep -m1 'model name' /proc/cpuinfo || true
    grep -m1 'flags' /proc/cpuinfo | tr ' ' '\n' | grep -E 'rdtsc|constant_tsc|tsc' | tr '\n' ' ' || true
    echo
    if command -v taskset >/dev/null 2>&1; then echo "taskset=$(command -v taskset)"; fi
} > "$RAW/env.txt" 2>&1
cat "$RAW/env.txt"

# ---------------------------------------------------------------------------
# 0. 从缺陷基线提交提取原始实现作为对照（固定 sha，不受后续提交影响）
# ---------------------------------------------------------------------------
echo ""
echo "== 0. 提取 HEAD 缺陷基线对照快照 @ $REF_SHA =="
git -C "$ROOT" show "$REF_SHA:src/dangling.c"   > "$VER/ref/dangling.c"
git -C "$ROOT" show "$REF_SHA:include/dangling.h" > "$VER/ref/dangling.h"
git -C "$ROOT" show "$REF_SHA:tests/test_dangling.c" > "$VER/ref/test_dangling_orig.c"
echo "ref snapshot:"; wc -l "$VER/ref/dangling.c" "$VER/ref/dangling.h" "$VER/ref/test_dangling_orig.c"

# 驱动源码各自在首行 #define _GNU_SOURCE，编译参数不再重复 -D
DRV_CFLAGS="-std=c11 -Wall -Wextra -O2 -g"
PROJ_CFLAGS="-D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I$ROOT/include -g"

# ---------------------------------------------------------------------------
# 1. 编译探针与驱动
# ---------------------------------------------------------------------------
echo ""
echo "== 1. 编译验证工具 =="
build_step boxlog "$CC" $DRV_CFLAGS -I"$VER" -c "$VER/boxlog.c" -o "$B/boxlog.o"

# R1 驱动：fixed / ref 各一，fixed 另有 ASan+UBSan 版，ref 另有 ASan 版
build_step check_fixed "$CC" $DRV_CFLAGS -I"$VER" -I"$ROOT/include" \
    "$VER/drivers/check_postfree.c" "$B/boxlog.o" "$ROOT/src/dangling.c" \
    -o "$B/check_fixed"
build_step check_ref "$CC" $DRV_CFLAGS -I"$VER" -I"$VER/ref" \
    "$VER/drivers/check_postfree.c" "$B/boxlog.o" "$VER/ref/dangling.c" \
    -o "$B/check_ref"
build_step check_fixed_asan "$CC" $DRV_CFLAGS \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$VER" -I"$ROOT/include" \
    "$VER/drivers/check_postfree.c" "$B/boxlog.o" "$ROOT/src/dangling.c" \
    -o "$B/check_fixed_asan"
build_step boxlog_tsan "$CC" $DRV_CFLAGS -fsanitize=thread \
    -fno-omit-frame-pointer -I"$VER" -c "$VER/boxlog.c" -o "$B/boxlog_tsan.o"
build_step check_fixed_tsan "$CC" $DRV_CFLAGS -fsanitize=thread \
    -fno-omit-frame-pointer \
    -I"$VER" -I"$ROOT/include" \
    "$VER/drivers/check_postfree.c" "$B/boxlog_tsan.o" "$ROOT/src/dangling.c" \
    -o "$B/check_fixed_tsan"
build_step check_ref_asan "$CC" $DRV_CFLAGS \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$VER" -I"$VER/ref" \
    "$VER/drivers/check_postfree.c" "$B/boxlog.o" "$VER/ref/dangling.c" \
    -o "$B/check_ref_asan"

# R2 内容探针
build_step content_fixed "$CC" $DRV_CFLAGS -I"$VER" -I"$ROOT/include" \
    "$VER/drivers/content_match.c" "$ROOT/src/dangling.c" -o "$B/content_fixed"
build_step content_ref "$CC" $DRV_CFLAGS -I"$VER" -I"$VER/ref" \
    "$VER/drivers/content_match.c" "$VER/ref/dangling.c" -o "$B/content_ref"

# R3 P99 探针：项目默认档位（无优化 -O0 -g）与发布档位 -O2
build_step p99_o0 "$CC" $PROJ_CFLAGS -O0 \
    "$VER/drivers/read_p99.c" "$ROOT/src/dangling.c" -lpthread -o "$B/p99_o0"
build_step p99_o2 "$CC" $DRV_CFLAGS -I"$ROOT/include" \
    "$VER/drivers/read_p99.c" "$ROOT/src/dangling.c" -lpthread -o "$B/p99_o2"

# 仓库原始 test_dangling（基线）plain 与 asan，用于缺陷对照证据
build_step ref_test_orig_plain "$CC" $PROJ_CFLAGS -I"$VER/ref" \
    "$VER/ref/test_dangling_orig.c" "$VER/ref/dangling.c" -o "$B/ref_test_orig_plain"
build_step ref_test_orig_asan "$CC" $PROJ_CFLAGS \
    -fsanitize=address,undefined -fno-omit-frame-pointer -I"$VER/ref" \
    "$VER/ref/test_dangling_orig.c" "$VER/ref/dangling.c" -o "$B/ref_test_orig_asan"

# 仓库自带（已更新为新契约的）test_dangling：用项目 Makefile 构建三种 MODE
J="$(command -v nproc >/dev/null 2>&1 && echo "-j$(nproc)" || echo "")"
build_step project_build_plain make -C "$ROOT" MODE=plain $J build/plain/test_dangling
build_step project_build_asan  make -C "$ROOT" MODE=asan  $J build/asan/test_dangling
build_step project_build_tsan  make -C "$ROOT" MODE=tsan  $J build/tsan/test_dangling

# taskset 绑核（有则用；程序内部也会 best-effort 绑 CPU15）
if command -v taskset >/dev/null 2>&1; then PIN=(taskset -c 15); else PIN=(); fi

# ---------------------------------------------------------------------------
# 2. R1 —— 释放后读的返回检查（四份运行：fixed HF/LF 为判定对象；
#    ref HF/LF 为缺陷对照；另加 fixed ASan 与仓库测试三模式）
# ---------------------------------------------------------------------------
echo ""
echo "== 2. R1 释放后读返回检查 =="
run_step r1_fixed_hf "$B/check_fixed" --impl fixed --mode hf \
    --log "$LOGD/log_hf.jsonl" --summary "$RAW/r1_fixed_hf.json" \
    --hf-iters 200000
run_step r1_fixed_lf "$B/check_fixed" --impl fixed --mode lf \
    --log "$LOGD/log_lf.jsonl" --summary "$RAW/r1_fixed_lf.json" \
    --delay 3 --lf-repeats 16 --pace-ms 200
run_step r1_ref_hf "$B/check_ref" --impl ref --mode hf \
    --log "$RAW/ref_hf.jsonl" --summary "$RAW/r1_ref_hf.json" \
    --hf-iters 200000
run_step r1_ref_lf "$B/check_ref" --impl ref --mode lf \
    --log "$RAW/ref_lf.jsonl" --summary "$RAW/r1_ref_lf.json" \
    --delay 3 --lf-repeats 16 --pace-ms 200
run_step r1_fixed_asan_hf env ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
    "$B/check_fixed_asan" --impl fixed --mode hf \
    --log "$RAW/asan_hf.jsonl" --summary "$RAW/r1_fixed_asan_hf.json" \
    --hf-iters 20000
run_step r1_fixed_asan_lf env ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
    "$B/check_fixed_asan" --impl fixed --mode lf \
    --log "$RAW/asan_lf.jsonl" --summary "$RAW/r1_fixed_asan_lf.json" \
    --delay 2 --lf-repeats 4 --pace-ms 50
# TSan 在 WSL2 6.18 内核 + ASLR 下需 setarch -R 关闭地址随机化，
# 否则运行时直接 FATAL "unexpected memory mapping"（环境问题，非代码问题）。
SETARCH=(setarch "$(uname -m)" -R)
run_step r1_fixed_tsan_hf "${SETARCH[@]}" env TSAN_OPTIONS=halt_on_error=1 \
    "$B/check_fixed_tsan" --impl fixed --mode hf \
    --log "$RAW/tsan_hf.jsonl" --summary "$RAW/r1_fixed_tsan_hf.json" \
    --hf-iters 20000
run_step r1_fixed_tsan_lf "${SETARCH[@]}" env TSAN_OPTIONS=halt_on_error=1 \
    "$B/check_fixed_tsan" --impl fixed --mode lf \
    --log "$RAW/tsan_lf.jsonl" --summary "$RAW/r1_fixed_tsan_lf.json" \
    --delay 2 --lf-repeats 4 --pace-ms 50
run_step project_dangling_plain "$ROOT/build/plain/test_dangling"
run_step project_dangling_asan env ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
    "$ROOT/build/asan/test_dangling"
run_step project_dangling_tsan "${SETARCH[@]}" env TSAN_OPTIONS=halt_on_error=1 \
    "$ROOT/build/tsan/test_dangling"
run_step ref_orig_plain "$B/ref_test_orig_plain"
run_step ref_orig_asan env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    "$B/ref_test_orig_asan"

# ---------------------------------------------------------------------------
# 3. R2 —— 未释放内容逐字节比对
# ---------------------------------------------------------------------------
echo ""
echo "== 3. R2 未释放内容比对 =="
run_step r2_fixed "$B/content_fixed" --out "$RAW/r2_fixed.json" \
    --label fixed-redo
run_step r2_ref "$B/content_ref" --out "$RAW/r2_ref.json" \
    --label head-baseline

# ---------------------------------------------------------------------------
# 4. R3 —— 单次读 P99
# ---------------------------------------------------------------------------
echo ""
echo "== 4. R3 单次读 P99（每档 5 轮 x 300 万样本）=="
run_step r3_p99_o0 "${PIN[@]}" "$B/p99_o0" --out "$RAW/r3_p99_o0.json" \
    --label O0-Makefile-default --samples 3000000 --rounds 5 --pin-cpu 15
run_step r3_p99_o2 "${PIN[@]}" "$B/p99_o2" --out "$RAW/r3_p99_o2.json" \
    --label O2-release --samples 3000000 --rounds 5 --pin-cpu 15

# ---------------------------------------------------------------------------
# 5. 生成四份结果报告（分开的四个产物）
# ---------------------------------------------------------------------------
echo ""
echo "== 5. 生成四份结果报告 =="
$PY "$VER/report_r1.py" \
    --raw "$RAW" --status "$STATUS" \
    --out-json "$ART/r1_postfree.json" --out-txt "$ART/r1_postfree.txt"
R1_RC=$?
$PY "$VER/compare_content.py" \
    "$RAW/r2_fixed.json" "$RAW/r2_ref.json" \
    "$ART/r2_content.json" "$ART/r2_content.txt"
R2_RC=$?
$PY "$VER/summarize_p99.py" \
    "$ART/r3_read_p99.json" "$ART/r3_read_p99.txt" \
    "O0-Makefile-default=$RAW/r3_p99_o0.json" \
    "O2-release=$RAW/r3_p99_o2.json"
R3_RC=$?
$PY "$VER/audit_log.py" \
    --hf "$LOGD/log_hf.jsonl" --lf "$LOGD/log_lf.jsonl" \
    --summary-hf "$RAW/r1_fixed_hf.json" \
    --summary-lf "$RAW/r1_fixed_lf.json" \
    --out-json "$ART/r4_log_order.json" --out-txt "$ART/r4_log_order.txt"
R4_RC=$?
$PY "$VER/make_report_md.py" "$ART"
MD_RC=$?

# 清理原型二进制（若存在于 build/）
rm -f "$ROOT/build/proto_p99_o0" "$ROOT/build/proto_p99_o2" 2>/dev/null || true

echo ""
echo "######################################################################"
echo "# 汇总退出码: R1=$R1_RC R2=$R2_RC R3=$R3_RC R4=$R4_RC MD=$MD_RC"
if [ "$R1_RC" -eq 0 ] && [ "$R2_RC" -eq 0 ] && [ "$R3_RC" -eq 0 ] && \
   [ "$R4_RC" -eq 0 ] && [ "$MD_RC" -eq 0 ]; then
    echo "# OVERALL: PASS —— 四项验收全部通过"
    echo "######################################################################"
    exit 0
fi
echo "# OVERALL: FAIL —— 见 artifacts/r1..r4 报告"
echo "######################################################################"
exit 1
