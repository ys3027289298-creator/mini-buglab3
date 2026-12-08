#!/usr/bin/env bash
#
# 一轮压测：起服务端 -> POST /run 触发两档构建与四份验收 ->
# 结果落 SQLite 响应表 -> 前端按接口取回 -> 做 O0/O2 一致性校验。
# 压测跑一轮即可复现；开优化(O2)和不带优化(O0)各跑一次。
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
PORT="${ACCEPT_PORT:-8077}"
export ACCEPT_PORT="$PORT"
BASE="http://127.0.0.1:$PORT"

echo "== 启动验收服务端 :$PORT"
python3 -I "$HERE/server.py" >/tmp/stackret_accept_server.log 2>&1 &
SRV_PID=$!
trap 'kill $SRV_PID 2>/dev/null || true' EXIT

# 等端口就绪
for _ in $(seq 1 50); do
    if curl -sf "$BASE/health" >/dev/null 2>&1; then break; fi
    sleep 0.2
done

echo "== 触发一轮压测（O0 与 O2 各一次，结果落库）"
RESP="$(curl -sf -X POST "$BASE/run")"
RUN_ID="$(python3 -I -c 'import json,sys; print(json.load(sys.stdin)["run_id"])' <<<"$RESP")"
echo "== run_id = $RUN_ID"

echo
echo "== 前端按接口取回内容"
python3 -I "$HERE/frontend.py" results "$RUN_ID"

echo
echo "== O0/O2 一致性校验（两次结果不同就露）"
python3 -I "$HERE/frontend.py" consistency "$RUN_ID"

echo
echo "== 数据库响应表内容核对"
sqlite3 "$ROOT/artifacts/acceptance/stackret_accept.db" \
  ".headers on" ".mode column" \
  "SELECT opt_level, check_name, exit_code, verdict,
          printf('%.2f', p99_ns_n8) AS p99_n8,
          printf('%.2f', p99_ns_n63) AS p99_n63
   FROM response_table WHERE run_id='$RUN_ID' ORDER BY check_name, opt_level;"

echo
echo "== 压测完成，run_id=$RUN_ID，服务端日志: /tmp/stackret_accept_server.log"
