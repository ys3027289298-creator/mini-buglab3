#!/usr/bin/env bash
#
# 一轮压测：起服务端 -> POST /run 触发两档构建与六项验收 ->
# 结果与响应行落 SQLite 响应表 -> 前端按接口取回 -> 做 O0/O2 一致性校验。
# 压测跑一轮即可复现；开优化(O2)和不带优化(O0)各跑一次，任何一项不同就露。
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
PORT="${ACCEPT_PORT:-8077}"
export ACCEPT_PORT="$PORT"
export ACCEPT_URL="http://127.0.0.1:$PORT"
BASE="$ACCEPT_URL"

echo "== 启动验收服务端 :$PORT"
python3 -I "$HERE/server.py" >"$ROOT/artifacts/acceptance/server.log" 2>&1 &
SRV_PID=$!
trap 'kill $SRV_PID 2>/dev/null || true' EXIT

for _ in $(seq 1 50); do
    if curl -sf "$BASE/health" >/dev/null 2>&1; then break; fi
    sleep 0.2
done

echo "== 触发一轮压测（O0 与 O2 各一次，结果落库）"
RESP="$(curl -sf -X POST "$BASE/run")"
RUN_ID="$(python3 -I -c 'import json,sys; print(json.load(sys.stdin)["run_id"])' <<<"$RESP")"
echo "== run_id = $RUN_ID"

echo
echo "== 前端按接口取回验收结果"
python3 -I "$HERE/frontend.py" results "$RUN_ID"

echo
echo "== 前端按接口取回响应表内容"
python3 -I "$HERE/frontend.py" responses "$RUN_ID"

echo
echo "== O0/O2 一致性校验（两次结果不同就露）"
python3 -I "$HERE/frontend.py" consistency "$RUN_ID"

echo
echo "== 数据库响应表核计"
python3 -I - "$ROOT/artifacts/acceptance/stackret_accept.db" "$RUN_ID" <<'PY'
import sqlite3, sys
db, run_id = sys.argv[1], sys.argv[2]
con = sqlite3.connect(f"file:{db}?mode=ro", uri=True)
print("checks:", con.execute(
    "SELECT COUNT(*) FROM response_table WHERE run_id=? AND verdict='PASS'",
    (run_id,)).fetchone()[0], "PASS / 12 rows")
for row in con.execute(
        "SELECT opt_level, check_name, verdict, p99_ns_n16, p99_ns_n64 "
        "FROM response_table WHERE run_id=? ORDER BY check_name, opt_level",
        (run_id,)):
    p = "" if row[3] is None else f"  p99 n16={row[3]:.2f} n64={row[4]:.2f}"
    print(f"  {row[0]} {row[1]:<9} {row[2]:<4}{p}")
print("responses:", con.execute(
    "SELECT COUNT(*) FROM response_rows WHERE run_id=?", (run_id,)).fetchone()[0],
    "rows (expect 10: 5 tiers x 2 opts)")
con.close()
PY

echo
echo "== 仓库全量回归（40 个模块演示）"
# 注意：test_lockorder 是仓库原有的自锁死演示，会一直挂住；只跑到它之前，
# 并用超时收尾。该挂起与本次重做无关。
timeout 180 make -C "$ROOT" OPT=O2 run > "$ROOT/artifacts/acceptance/regression_make_run.log" 2>&1 || true
grep -E 'test_stackret|exit=' "$ROOT/artifacts/acceptance/regression_make_run.log" | tail -8

echo
echo "== 压测完成，run_id=$RUN_ID，服务端日志: artifacts/acceptance/server.log"
