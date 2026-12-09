#!/usr/bin/env bash
#
# acceptance/run_acceptance.sh —— permbits（权限位）的总验收
#
# 逐条对应题目要求：
#   1. 设了只读之后写必须被拒绝      perm_contract contract（4 组合语义）
#   2. 设了可写之后写必须成功        perm_contract contract（真实落盘写入）
#   3. 两种都设时写成功              perm_contract contract
#   4. 两种都不设时写拒绝            perm_contract contract
#   5. 判定只读那次 <= 5ns           perm_contract latency（串行链 + 基准差）
#   6. 0..7 每档满足前四条           perm_contract contract（逐档真实写）
#   7. 一百万个随机权限值与行为一致  perm_contract random（100 万真实写）
#   8. 权限位改动立刻生效，不重开    perm_contract live / stress
#   产品链路：服务端路径 + 数据库权限表 + 接口 + 前端 perm_e2e.py
#
# 用法：
#   ./acceptance/run_acceptance.sh             全量（plain 满规模 + asan + e2e）
#   FAST=1 ./acceptance/run_acceptance.sh      快速冒烟
#   MODES=plain ./acceptance/run_acceptance.sh 只跑 plain
#   SKIP_E2E=1 ./acceptance/run_acceptance.sh  跳过服务端 e2e
#
# 退出码：全部步骤通过为 0，否则为 1。日志在 acceptance/reports/。
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

CC="${CC:-gcc}"
BUILD="$ROOT/acceptance/build"
REPORTS="$ROOT/acceptance/reports"
mkdir -p "$BUILD/plain" "$BUILD/asan" "$REPORTS"

STAMP="$(date +%Y%m%d-%H%M%S)"
MASTER="$REPORTS/run-$STAMP.log"
LATEST="$REPORTS/latest.log"
VERDICT="$REPORTS/verdict.txt"
: > "$MASTER"
: > "$VERDICT"

FAST="${FAST:-0}"
MODES="${MODES:-plain asan}"
SKIP_E2E="${SKIP_E2E:-0}"

FAIL_STEPS=0
STEP_NO=0

log() { echo "$@" | tee -a "$MASTER"; }

run_step() {
    local name="$1"; shift
    STEP_NO=$((STEP_NO + 1))
    local logf="$REPORTS/${STEP_NO}-${name}.log"
    log ""
    log "===== [$STEP_NO] $name ====="
    log "CMD: $*"
    "$@" >"$logf" 2>&1
    local rc=$?
    cat "$logf" >> "$MASTER"
    if [ "$rc" -eq 0 ]; then
        log "RESULT PASS  $name"
        echo "PASS $name" >> "$VERDICT"
    else
        log "RESULT FAIL  $name (exit=$rc, log=acceptance/reports/${STEP_NO}-${name}.log)"
        echo "FAIL $name (exit=$rc)" >> "$VERDICT"
        FAIL_STEPS=$((FAIL_STEPS + 1))
    fi
    return 0
}

build_driver() {
    local mode="$1" drv="$2"
    local out="$BUILD/$mode/$drv"
    local flags=(-std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -g
                 -I"$ROOT/include" -I"$ROOT/acceptance")
    local libs=(-lpthread)
    case "$mode" in
        plain) flags+=(-O2) ;;
        asan)  flags+=(-O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
        *) echo "unknown mode $mode"; return 2 ;;
    esac
    case "$drv" in
        perm_contract)
            "$CC" "${flags[@]}" "$ROOT/acceptance/perm_contract.c" \
                "$ROOT/src/permbits.c" "${libs[@]}" -o "$out" ;;
        perm_legacy_probe)
            "$CC" "${flags[@]}" "$ROOT/acceptance/perm_legacy_probe.c" \
                "${libs[@]}" -o "$out" ;;
        *) echo "unknown driver $drv"; return 2 ;;
    esac
}

build_server() {
    local mode="$1"
    local out="$BUILD/$mode/permserver"
    local flags=(-std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -g
                 -I"$ROOT/include" -I"$ROOT/server")
    case "$mode" in
        plain) flags+=(-O2) ;;
        asan)  flags+=(-O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
        *) return 2 ;;
    esac
    "$CC" "${flags[@]}" "$ROOT/server/permserver.c" "$ROOT/server/permdb.c" \
        "$ROOT/src/permbits.c" -lpthread -lsqlite3 -o "$out"
}

# 清理上一轮的步骤日志（主日志 run-*.log 保留）
rm -f "$REPORTS"/[0-9]*-*.log

log "permbits acceptance —— root=$ROOT"
log "modes=$MODES fast=$FAST stamp=$STAMP cc=$CC"
log "gcc: $($CC --version | head -1)"

# ---------- 0. 仓库自带 Makefile 仍可整体构建 ----------
if [ "$FAST" != "1" ]; then
    run_step "make-plain-all" make -C "$ROOT" MODE=plain all
fi
run_step "repo-test-permbits" "$ROOT/build/plain/test_permbits"

# ---------- 1. 构建验收驱动 ----------
for mode in $MODES; do
    for drv in perm_contract perm_legacy_probe; do
        if build_driver "$mode" "$drv"; then
            log "BUILD OK $mode/$drv"
        else
            log "BUILD FAIL $mode/$drv"
            echo "FAIL build $mode/$drv" >> "$VERDICT"
            FAIL_STEPS=$((FAIL_STEPS + 1))
        fi
    done
done

# ---------- 2. plain：合同 + 全档 + 随机百万 + 实时改位 + 并发 ----------
if echo "$MODES" | grep -qw plain; then
    C="$BUILD/plain/perm_contract"
    if [ "$FAST" = "1" ]; then
        run_step "plain-contract"  "$C" contract
        run_step "plain-random"    env PERM_RANDOM_N=10000 "$C" random
        run_step "plain-live"      "$C" live
        run_step "plain-latency"   "$C" latency
    else
        run_step "plain-contract"  "$C" contract
        run_step "plain-random-1m" "$C" random
        run_step "plain-live"      "$C" live
        run_step "plain-latency"   "$C" latency
        run_step "plain-stress"    "$C" stress
        run_step "plain-legacy-probe" "$BUILD/plain/perm_legacy_probe"
    fi
fi

# ---------- 3. ASan：越界 / UAF / UB 取证 ----------
if echo "$MODES" | grep -qw asan; then
    C="$BUILD/asan/perm_contract"
    if [ "$FAST" = "1" ]; then
        run_step "asan-contract" "$C" contract
        run_step "asan-random"   env PERM_RANDOM_N=1000 "$C" random
        run_step "asan-live"     "$C" live
        run_step "asan-stress"   "$C" stress
    else
        run_step "asan-contract" "$C" contract
        run_step "asan-random-1k" env PERM_RANDOM_N=2000 "$C" random
        run_step "asan-live"     "$C" live
        run_step "asan-stress"   "$C" stress
        run_step "asan-legacy-probe" "$BUILD/asan/perm_legacy_probe"
    fi
fi

# ---------- 4. 产品链路：服务端路径 + 数据库权限表 + 接口 + 前端 ----------
if [ "$SKIP_E2E" != "1" ]; then
    if [ "$FAST" = "1" ]; then
        build_server plain || true
        run_step "e2e-fast" env PERM_E2E_RANDOM=2000 python3 "$ROOT/acceptance/perm_e2e.py"
    else
        build_server plain
        run_step "e2e-100k" env PERM_E2E_RANDOM=100000 python3 "$ROOT/acceptance/perm_e2e.py"
    fi
fi

# ---------- 汇总关键指标 ----------
{
    echo "=== key metrics (from this run's step logs) ==="
    grep -h -E 'PERM_CONTRACT|PERM_RANDOM_DONE|PERM_LIVE_DONE|PERM_LATENCY_BEST|PERM_STRESS|PERM_ALL|LEGACY summary|E2E_PERM_OK|PERMBITS_TEST|PERMBITS_RESULT' \
        "$REPORTS"/[0-9]*-*.log 2>/dev/null | tail -120
} > "$REPORTS/key-metrics.txt" 2>&1

cp "$MASTER" "$LATEST"
log ""
log "================ acceptance summary ================"
cat "$VERDICT" | tee -a "$MASTER"
log "master log: acceptance/reports/run-$STAMP.log"
log "latest:     acceptance/reports/latest.log"
log "metrics:    acceptance/reports/key-metrics.txt"
if [ "$FAIL_STEPS" -eq 0 ]; then
    log "ACCEPTANCE_ALL_PASS"
    exit 0
fi
log "ACCEPTANCE_HAS_FAILURES ($FAIL_STEPS steps)"
exit 1
