#!/usr/bin/env bash
# 端到端冒烟：重建应用 -> 用九个调用点流水线重建日志库 -> 启动 HTTP 服务
# -> 跑 tools/api_smoke.py 断言接口/新语义/前端 -> 停服务。
# 日志：artifacts/acceptance/api_smoke.log
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# 共享机器上 18080 可能被并行任务占用；未显式指定 PORT 时让内核分配空闲端口。
if [ -z "${PORT:-}" ]; then
  PORT="$(python3 -I -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')"
fi
DB="$ROOT/artifacts/rowlog.db"
WEB="$ROOT/web"
OUT="$ROOT/artifacts/acceptance"
LOG="$OUT/api_smoke.log"

mkdir -p "$OUT" "$ROOT/artifacts"
make -C "$ROOT/app" all || { echo "app build failed"; exit 1; }

echo "[e2e] nine-site migration self-check + rebuild log db via pipeline"
rm -f "$DB" "$DB"-wal "$DB"-shm
{
  echo "==== rowpipe --selfcheck（九个调用点新语义） ===="
  "$ROOT/app/build/rowpipe" --selfcheck
  echo
  echo "==== rowpipe 流水线（95 样本 x 2 轮 x 9 站点） ===="
  "$ROOT/app/build/rowpipe" --db "$DB" \
    --samples "$ROOT/acceptance/samples/real_rows.tsv" --cycles 2
} > "$OUT/callsites.log" 2>&1 || { echo "pipeline/selfcheck failed"; tail -30 "$OUT/callsites.log"; exit 1; }
grep -q 'SELFCHECK PASS' "$OUT/callsites.log" || { echo "selfcheck did not pass"; tail -30 "$OUT/callsites.log"; exit 1; }

echo "[e2e] start rowserver on 127.0.0.1:$PORT"
"$ROOT/app/build/rowserver" --db "$DB" --webroot "$WEB" --port "$PORT" \
  > "$ROOT/artifacts/rowserver.log" 2>&1 &
SRV=$!
cleanup() { kill "$SRV" 2>/dev/null; wait "$SRV" 2>/dev/null; }
trap cleanup EXIT

for i in $(seq 1 60); do
  if curl -sf "http://127.0.0.1:$PORT/healthz" >/dev/null 2>&1; then break; fi
  sleep 0.1
done

echo "[e2e] run api smoke client"
python3 -I "$ROOT/tools/api_smoke.py" "http://127.0.0.1:$PORT" 2>&1 | tee "$LOG"
rc=${PIPESTATUS[0]}

echo "[e2e] server log tail:"
tail -5 "$ROOT/artifacts/rowserver.log" 2>/dev/null | sed 's/^/  /'
exit $rc
