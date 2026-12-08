#!/usr/bin/env bash
# 启动日志接口与前端：http://127.0.0.1:18080/
# 若日志库不存在，先用九个调用点流水线生成。
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PORT="${PORT:-18080}"
DB="$ROOT/artifacts/rowlog.db"

make -C "$ROOT/app" all
if [ ! -f "$DB" ]; then
  mkdir -p "$ROOT/artifacts"
  "$ROOT/app/build/rowpipe" --db "$DB" \
    --samples "$ROOT/acceptance/samples/real_rows.tsv" --cycles 2
fi
exec "$ROOT/app/build/rowserver" --db "$DB" --webroot "$ROOT/web" --port "$PORT"
