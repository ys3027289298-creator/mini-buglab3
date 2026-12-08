#!/bin/sh
# 运维曲线链路：采集 -> 运维表 -> 查询 API -> 前端。
#   1. 构建 fd_opsd（监听 /api/fd）与 fd_ops_api 自测
#   2. 每小时跑一次 ops/collect_fd.py 写一行
#   3. ops/serve_api.py 读表并提供 /api/fd_series 与静态页面
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
DB=${1:-build/ops/fd_ops.db}
mkdir -p "$(dirname "$DB")"

sh ops/build.sh

echo "== ops api selftest =="
./build/ops/test_ops_api

echo "== seed hourly rows (simulated) =="
# 演示/测试用：用 --now 逐小时写入，演示“每小时一行”
python3 -I ops/collect_fd.py --db "$DB" --snapshot-bin ./build/ops/fd_opsd \
    --now "2026-12-08T00:00:00Z"
python3 -I ops/collect_fd.py --db "$DB" --snapshot-bin ./build/ops/fd_opsd \
    --now "2026-12-08T01:00:00Z"
python3 -I ops/collect_fd.py --db "$DB" --snapshot-bin ./build/ops/fd_opsd \
    --now "2026-12-08T02:00:00Z"

echo "== rows =="
sqlite3 "$DB" "SELECT ts_hour, live_fds, capacity, source FROM fd_ops ORDER BY ts_hour;"

echo "== serve =="
echo "  python3 -I ops/serve_api.py --db $DB --www ops/web --port 8100"
echo "  前端: http://127.0.0.1:8100/   接口: http://127.0.0.1:8100/api/fd_series?hours=48"
