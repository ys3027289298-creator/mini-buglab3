#!/usr/bin/env bash
# 一键验证入口（四份验收分开测 + 仓库契约测试 + 端到端接口/前端 + 基线证据）。
# 用法: ./verify.sh
# 产物: artifacts/acceptance/{r1_integrity,r2_truncation,r3_return_codes,r4_p99}*.log,
#       summary.md, results.json, contract_test*.log, api_smoke.log, baseline_overflow.log,
#       callsites.log
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"
OUT="$ROOT/artifacts/acceptance"
mkdir -p "$OUT"
rc=0

section() { echo; echo "============================================================"; echo "== $*"; echo "============================================================"; }

section "[1/5] 仓库内置契约测试（plain，Makefile 同款 flags）"
if make MODE=plain build/plain/test_sprintf2 > /tmp/verify_make_plain.log 2>&1; then
  ./build/plain/test_sprintf2 > "$OUT/contract_test.log" 2>&1
  c=$?
  tail -3 "$OUT/contract_test.log"
  [ $c -eq 0 ] || { echo "contract plain FAILED"; rc=1; }
else
  echo "make plain build FAILED"; tail -20 /tmp/verify_make_plain.log; rc=1
fi

section "[2/5] 仓库内置契约测试（ASan+UBSan）"
if make MODE=asan build/asan/test_sprintf2 > /tmp/verify_make_asan.log 2>&1; then
  ./build/asan/test_sprintf2 > "$OUT/contract_test_asan.log" 2>&1
  c=$?
  tail -3 "$OUT/contract_test_asan.log"
  grep -qiE 'AddressSanitizer|runtime error' "$OUT/contract_test_asan.log" && { echo "ASan reports found"; rc=1; }
  [ $c -eq 0 ] || { echo "contract asan FAILED"; rc=1; }
else
  echo "make asan build FAILED"; tail -20 /tmp/verify_make_asan.log; rc=1
fi

section "[3/5] 四份验收分开测试（R1 完整性 / R2 截断 / R3 返回值 / R4 分位数）"
./acceptance/run_acceptance.sh
[ $? -eq 0 ] || { echo "acceptance suites FAILED"; rc=1; }

section "[4/5] 九调用点流水线 + SQLite 日志表 + HTTP 接口 + 前端冒烟"
./scripts/e2e_smoke.sh
[ $? -eq 0 ] || { echo "e2e smoke FAILED"; rc=1; }

section "[5/5] 修复前栈写穿基线证据"
./tools/capture_baseline.sh

section "验收报告"
cat "$OUT/summary.md" 2>/dev/null || echo "summary.md missing"

echo
if [ $rc -eq 0 ]; then
  echo "VERIFY ALL PASS"
else
  echo "VERIFY HAS FAILURES (rc=$rc)"
fi
exit $rc
