#!/usr/bin/env bash
# 逐条核验 dupclose 代际描述符表的八条指标：
#   plain   仓库 Makefile 默认 flags（-g -O0），主验收证据；
#   o2      单独 -O2 构建，作为 30ns 关闭预算的生产优化构建证据；
#   asan    Makefile MODE=asan（address+undefined），查内存/未定义行为/泄漏；
#   tsan    Makefile MODE=tsan，用 setarch -R 绕过本机 WSL2 内核的 TSAN 映射冲突；
#   make all 确认 40 个测试目标在改动后仍全部可编译链接（不运行，
#           基线 test_lockorder 本身是有意的非递归锁自死锁演示）。
# 产物落在 results/ 下，供评审与 A 侧验收脚本复核。
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
mkdir -p results build/o2
FAIL=0

assert_green() {
    local log="$1" tag="$2"
    if grep -q 'DUPLOSEC_ACCEPTANCE result=PASS' "$log"; then
        echo "== [${tag}] GREEN"
    else
        echo "== [${tag}] NOT GREEN"
        grep -E '^dupclose: FAIL|ERROR:|runtime error|SUMMARY:|FATAL' "$log" | head -40
        FAIL=1
    fi
}

# ---- plain：仓库标准构建 ----
echo "== [plain] make build/plain/test_dupclose"
if make build/plain/test_dupclose >results/build_plain.log 2>&1; then
    FDT_CSV=results/dupclose_tier_sweep.csv ./build/plain/test_dupclose \
        >results/checks_plain.txt 2>&1
    echo "== [plain] exit=$? -> results/checks_plain.txt"
    tail -12 results/checks_plain.txt
    assert_green results/checks_plain.txt plain
else
    echo "== [plain] BUILD FAILED"; tail -30 results/build_plain.log; FAIL=1
fi

# ---- o2：优化构建，计时阈值以此与 plain 共同作证 ----
echo "== [o2] gcc -O2 standalone"
if gcc -O2 -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude \
        tests/test_dupclose.c src/dupclose.c -lpthread \
        -o build/o2/test_dupclose >results/build_o2.log 2>&1; then
    FDT_CSV=results/dupclose_tier_sweep_o2.csv ./build/o2/test_dupclose \
        >results/checks_o2.txt 2>&1
    echo "== [o2] exit=$? -> results/checks_o2.txt"
    grep -E 'metric5|DUPLOSEC_ACCEPTANCE|criterion \[5\]' results/checks_o2.txt
    assert_green results/checks_o2.txt o2
else
    echo "== [o2] BUILD FAILED"; cat results/build_o2.log; FAIL=1
fi

# ---- 消毒模式 ----
run_sanitizer() {
    local mode="$1"; local bin="build/${mode}/test_dupclose"
    local log="results/checks_${mode}.txt"
    echo "== [${mode}] make MODE=${mode} ${bin}"
    if ! make "MODE=${mode}" "${bin}" >"results/build_${mode}.log" 2>&1; then
        echo "== [${mode}] BUILD FAILED"; tail -30 "results/build_${mode}.log"; FAIL=1; return
    fi
    echo "== [${mode}] run"
    if [ "${mode}" = asan ]; then
        FDT_CSV="results/dupclose_tier_sweep_${mode}.csv" \
            env ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 \
            "${bin}" >"${log}" 2>&1
    else
        # 本机 WSL2 6.18 内核下 TSAN 运行时会报 unexpected memory mapping，
        # 关闭 ASLR（setarch -R）后正常；这是环境问题，与被测代码无关。
        FDT_CSV="results/dupclose_tier_sweep_${mode}.csv" \
            setarch "$(uname -m)" -R env TSAN_OPTIONS=halt_on_error=1 \
            "${bin}" >"${log}" 2>&1
    fi
    echo "== [${mode}] exit=$? -> ${log}"
    tail -12 "${log}"
    if grep -q 'FATAL: ThreadSanitizer: unexpected memory mapping' "${log}"; then
        echo "== [${mode}] TSAN runtime blocked by kernel memory layout even under setarch"
        FAIL=1
    else
        assert_green "${log}" "${mode}"
    fi
}
run_sanitizer asan
run_sanitizer tsan

# ---- 全量构建回归 ----
echo "== make all（全部测试目标可编译链接）"
if make all >results/build_all_plain.log 2>&1; then
    echo "== make all exit=0"
else
    echo "== make all FAILED"; tail -40 results/build_all_plain.log; FAIL=1
fi

echo
if [ "${FAIL}" -eq 0 ]; then
    echo "RUN_CHECKS: ALL MODES GREEN (plain/o2/asan/tsan + make all)"
else
    echo "RUN_CHECKS: FAILURES PRESENT"
fi
exit "${FAIL}"
