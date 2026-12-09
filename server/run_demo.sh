#!/usr/bin/env bash
# 一键端到端演示：编译 C 原生库 -> 起 fd_server（随机端口、临时 SQLite 与文件目录）
# -> 跑 demo_client 走完整 HTTP/数据库/磁盘核对 -> 关服务。
# 用法：bash server/run_demo.sh [port]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

bash server/build_native.sh

WORK="$(mktemp -d /tmp/dupclose_server_demo_XXXXXX)"
mkdir -p "$WORK/files" "$WORK/data"
DB="$WORK/data/fd_descriptors.db"
PORT="${1:-$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1]);s.close()')}"

echo "run_demo: work=$WORK port=$PORT db=$DB"

FDT_DB="$DB" FDT_LIB="$ROOT/server/libdupclose.so" FDT_CAP=6536 \
    python3 server/fd_server.py --host 127.0.0.1 --port "$PORT" \
    >"$WORK/server.log" 2>&1 &
SRV_PID=$!

cleanup() {
    kill "$SRV_PID" 2>/dev/null || true
    wait "$SRV_PID" 2>/dev/null || true
}
trap cleanup EXIT

# 等服务就绪（最多 ~10s）。
ready=0
for _ in $(seq 1 50); do
    if curl -fsS "http://127.0.0.1:${PORT}/api/health" >/dev/null 2>&1; then
        ready=1; break
    fi
    if ! kill -0 "$SRV_PID" 2>/dev/null; then
        echo "run_demo: server exited early; log:"; cat "$WORK/server.log"; exit 1
    fi
    sleep 0.2
done
[ "$ready" = 1 ] || { echo "run_demo: server not ready"; cat "$WORK/server.log"; exit 1; }

set +e
python3 -I server/demo_client.py \
    --base-url "http://127.0.0.1:${PORT}" \
    --dir "$WORK/files" --db "$DB"
CLIENT_RC=$?
set -e

echo
echo "run_demo: server log (tail):"
tail -15 "$WORK/server.log" || true
echo "run_demo: workdir kept at $WORK (db=$DB)"
exit "$CLIENT_RC"
