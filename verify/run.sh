#!/usr/bin/env bash
# 兼容仓库历史 verify/run.sh 约定的入口：实际验收逻辑在
# scripts/verify_ptrmove.sh（八条标准 + 纳秒闸门 + 服务端 E2E）。
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec bash "${HERE}/../scripts/verify_ptrmove.sh" "$@"
