#!/usr/bin/env bash
#
# acceptance/run_acceptance.sh —— callbackdel 删除契约的总验收
#
# 逐条对应题目要求：
#   1. 删除后不再被调用            cbs_contract sweep（N=1..10000 全档）
#                                  cbs_stress delete10k（零二次执行）
#   2. 在飞回调跑完再释放上下文     cbs_contract life / tiers（魔数+dtor）
#                                  ASan emit-storm（UAF 直接取证）
#   3. 删两次第二次失败             sweep 每档 + delete10k + dblrace
#                                  e2e HTTP 404
#   4. 删除后上下文可立刻释放/不等待  life 断言 remove 不阻塞 + reap 时机
#   5. 单次删除 <= 40ns             cbs_stress lat（中位数门限 + 分布）
#   6. 连续删一万次零二次执行        cbs_stress delete10k --scale 10000
#   7. N=1..10000 每档满足前四条     sweep 全量 + tiers 关键档（含 10000）
#   8. 执行中 + 已完成 == 总数       tiers 门控对账（phase 计数与库计数）
#   产品链路（回调表/接口/前端/批回收） tools/api_smoke.py（含重启恢复）
#
# 用法：
#   ./acceptance/run_acceptance.sh              全量（plain 满规模+asan/tsan 缩减）
#   FAST=1 ./acceptance/run_acceptance.sh       快速冒烟（规模缩小）
#   MODES=plain ./acceptance/run_acceptance.sh  只跑 plain
#   SKIP_E2E=1 ./acceptance/run_acceptance.sh   跳过服务端 e2e
#
# 退出码：全部步骤通过为 0，否则为 1。日志在 acceptance/reports/。
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

CC="${CC:-gcc}"
BUILD="$ROOT/acceptance/build"
REPORTS="$ROOT/acceptance/reports"
mkdir -p "$BUILD/plain" "$BUILD/asan" "$BUILD/tsan" "$REPORTS"

STAMP="$(date +%Y%m%d-%H%M%S)"
MASTER="$REPORTS/run-$STAMP.log"
LATEST="$REPORTS/latest.log"
VERDICT="$REPORTS/verdict.txt"
: > "$MASTER"
: > "$VERDICT"

FAST="${FAST:-0}"
MODES="${MODES:-plain asan tsan}"
SKIP_E2E="${SKIP_E2E:-0}"

FAIL_STEPS=0
STEP_NO=0

log() { echo "$@" | tee -a "$MASTER"; }

# run_step <名称> <命令> [参数...]
# 输出落到 acceptance/reports/<序号>-<名称>.log，同时追加进总日志。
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
    case "$mode" in
        plain) flags+=(-O2) ;;
        asan)  flags+=(-O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
        tsan)  flags+=(-O1 -fsanitize=thread) ;;
        *) echo "unknown mode $mode"; return 2 ;;
    esac
    "$CC" "${flags[@]}" "$ROOT/acceptance/$drv.c" "$ROOT/src/callbackdel.c" \
        -lpthread -o "$out"
}

# TSan 在本机 WSL2 内核需要 setarch -R 关闭 ASLR，否则启动即报
# "unexpected memory mapping"。tsan_run <二进制> [参数...]
tsan_run() {
    if command -v setarch >/dev/null 2>&1; then
        exec setarch "$(uname -m)" -R "$@"
    fi
    exec "$@"
}
export -f tsan_run 2>/dev/null || true

# 清掉上一轮的步骤日志（主日志 run-*.log 保留），让 key-metrics 只反映本轮。
rm -f "$REPORTS"/[0-9]*-*.log

log "callbackdel acceptance —— root=$ROOT"
log "modes=$MODES fast=$FAST stamp=$STAMP cc=$CC"
log "gcc: $($CC --version | head -1)"

# ---------- 0. 仓库自带 Makefile 仍可整体构建，重写的仓库测试通过 ----------
if [ "$FAST" != "1" ]; then
    run_step "make-plain-all" make -C "$ROOT" MODE=plain all
    run_step "repo-test-callbackdel" "$ROOT/build/plain/test_callbackdel"
fi

# ---------- 1. 构建验收驱动 ----------
for mode in $MODES; do
    for drv in cbs_contract cbs_stress; do
        if build_driver "$mode" "$drv"; then
            log "BUILD OK $mode/$drv"
        else
            log "BUILD FAIL $mode/$drv"
            echo "FAIL build $mode/$drv" >> "$VERDICT"
            FAIL_STEPS=$((FAIL_STEPS + 1))
        fi
    done
done

# ---------- 2. plain：全量契约 + 万次竞态 + 延迟 ----------
if echo "$MODES" | grep -qw plain; then
    C="$BUILD/plain/cbs_contract"
    S="$BUILD/plain/cbs_stress"
    if [ "$FAST" = "1" ]; then
        run_step "plain-sweep"            "$C" sweep 1000
        run_step "plain-tiers"            "$C" tiers --thread-max 256
        run_step "plain-life"             "$C" life --iters 200
        run_step "plain-delete10k"        "$S" delete10k --scale 1000 --work 8
        run_step "plain-dblrace"          "$S" dblrace --scale 1000
        run_step "plain-storm"            "$S" emit-storm --seconds 3 --emitters 4 --deleters 2 --scale 1000
        run_step "plain-lat"              "$S" lat --scale 2000 --trials 3
    else
        run_step "plain-sweep-n1-10000"   "$C" sweep 10000
        run_step "plain-tiers-full"       "$C" tiers --thread-max 10000
        run_step "plain-life-2000"        "$C" life --iters 2000
        run_step "plain-delete10k-10000"  "$S" delete10k --scale 10000 --work 16
        run_step "plain-dblrace-10000"    "$S" dblrace --scale 10000
        run_step "plain-emit-storm-8s"    "$S" emit-storm --seconds 8 \
              --emitters 8 --deleters 4 --scale 10000
        run_step "plain-lat-10k"          "$S" lat --scale 10000 --trials 5
    fi
fi

# ---------- 3. ASan：UAF / 越界 / UB 取证 ----------
if echo "$MODES" | grep -qw asan; then
    C="$BUILD/asan/cbs_contract"
    S="$BUILD/asan/cbs_stress"
    if [ "$FAST" = "1" ]; then
        run_step "asan-sweep"     "$C" sweep 100
        run_step "asan-tiers"      "$C" tiers --thread-max 32
        run_step "asan-life"       "$C" life --iters 50
        run_step "asan-delete10k" "$S" delete10k --scale 300 --work 4
        run_step "asan-dblrace"   "$S" dblrace --scale 300
        run_step "asan-storm"     "$S" emit-storm --seconds 2 --emitters 2 \
              --deleters 1 --scale 300
    else
        run_step "asan-sweep-300"     "$C" sweep 300
        run_step "asan-tiers-256"      "$C" tiers --thread-max 256
        run_step "asan-life-300"       "$C" life --iters 300
        run_step "asan-delete10k-2k"   "$S" delete10k --scale 2000 --work 4
        run_step "asan-dblrace-2k"     "$S" dblrace --scale 2000
        run_step "asan-storm-4s"       "$S" emit-storm --seconds 4 \
              --emitters 4 --deleters 2 --scale 2000
    fi
fi

# ---------- 4. TSan：数据竞争（WSL 需 setarch -R 关 ASLR） ----------
if echo "$MODES" | grep -qw tsan; then
    CT="$BUILD/tsan/cbs_contract"
    ST="$BUILD/tsan/cbs_stress"
    if [ "$FAST" = "1" ]; then
        run_step "tsan-sweep"     bash -c 'tsan_run "$@"' _ "$CT" sweep 100
        run_step "tsan-tiers"      bash -c 'tsan_run "$@"' _ "$CT" tiers --thread-max 32
        run_step "tsan-life"       bash -c 'tsan_run "$@"' _ "$CT" life --iters 50
        run_step "tsan-delete10k"  bash -c 'tsan_run "$@"' _ "$ST" delete10k --scale 200 --work 4
        run_step "tsan-dblrace"    bash -c 'tsan_run "$@"' _ "$ST" dblrace --scale 200
        run_step "tsan-storm"      bash -c 'tsan_run "$@"' _ "$ST" emit-storm --seconds 2 \
              --emitters 2 --deleters 1 --scale 300
    else
        run_step "tsan-sweep-200"     bash -c 'tsan_run "$@"' _ "$CT" sweep 200
        run_step "tsan-tiers-64"      bash -c 'tsan_run "$@"' _ "$CT" tiers --thread-max 64
        run_step "tsan-life-100"      bash -c 'tsan_run "$@"' _ "$CT" life --iters 100
        run_step "tsan-delete10k-500" bash -c 'tsan_run "$@"' _ "$ST" delete10k --scale 500 --work 4
        run_step "tsan-dblrace-500"   bash -c 'tsan_run "$@"' _ "$ST" dblrace --scale 500
        run_step "tsan-storm-3s"      bash -c 'tsan_run "$@"' _ "$ST" emit-storm --seconds 3 \
              --emitters 4 --deleters 2 --scale 1000
    fi
fi

# ---------- 5. 产品链路：服务端 + 回调表 + 接口 + 前端 + 批回收 ----------
if [ "$SKIP_E2E" != "1" ]; then
    run_step "app-build" make -C "$ROOT/app"
    run_step "e2e-api-smoke" python3 "$ROOT/tools/api_smoke.py"
fi

# ---------- 汇总关键指标 ----------
{
    echo "=== key metrics (from this run's step logs) ==="
    grep -h -E 'SWEEP_DONE|TIERS_DONE|LIFE_DONE|DELETE10K_RESULT|DELETE10K_PASS|DBLRACE_RESULT|DBLRACE_PASS|STORM_RESULT|STORM_PASS|LAT remove|LAT_PASS|E2E_SMOKE_OK|E2E_RESTART_OK' \
        "$REPORTS"/[0-9]*-*.log 2>/dev/null | tail -160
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
