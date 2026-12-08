#!/usr/bin/env bash
# 启动 cfgserver，用 tools/http_e2e.py 走“前端页面 -> 接口提交 -> 数据库 -> 变更日志”全链路。
set -euo pipefail
cd "$(dirname "$0")/.."

MODE=${MODE:-plain}
SERVER="build/${MODE}/cfgserver"
E2E_DIR=${E2E_DIR:-runtime/e2e}
PORT=${E2E_PORT:-18080}

if [ ! -x "$SERVER" ]; then
  make MODE="$MODE" server
fi

rm -rf "$E2E_DIR"
mkdir -p artifacts/measure
LOG=artifacts/measure/cfgserver.e2e.log

"$SERVER" --dir "$E2E_DIR" --web web --host 127.0.0.1 --port "$PORT" >"$LOG" 2>&1 &
PID=$!

cleanup() {
  kill -TERM "$PID" 2>/dev/null || true
  for _ in $(seq 1 50); do
    kill -0 "$PID" 2>/dev/null || break
    sleep 0.1
  done
  kill -KILL "$PID" 2>/dev/null || true
}
trap cleanup EXIT

# 等待就绪标记
for _ in $(seq 1 100); do
  if grep -q LISTENING "$LOG" 2>/dev/null; then break; fi
  if ! kill -0 "$PID" 2>/dev/null; then
    echo "cfgserver 启动失败，日志："
    cat "$LOG"
    exit 1
  fi
  sleep 0.1
done

E2E_BASE="http://127.0.0.1:${PORT}" E2E_DIR="$E2E_DIR" \
  python3 tools/http_e2e.py
