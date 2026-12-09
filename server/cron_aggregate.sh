#!/bin/sh
# 定时任务：每 5 分钟把新的请求耗时行汇总进 request_stats。
#
# 安装（crontab -e 里加一行；路径按实际仓库位置调整）：
#   */5 * * * * /home/ys/feedback/uidreczz28jSrwvaarP/server/cron_aggregate.sh >> /tmp/timeout_agg.log 2>&1
#
# 脚本不依赖当前目录；幂等，重复运行不会重复统计。
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DB=${TIMEOUT_DB:-$ROOT/artifacts/timeout.db}

if [ ! -f "$DB" ]; then
    echo "aggregate: no database at $DB" >&2
    exit 1
fi
exec python3 -I "$ROOT/server/aggregate.py" --db "$DB"
