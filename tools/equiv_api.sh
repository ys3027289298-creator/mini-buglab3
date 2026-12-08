#!/bin/sh
# 接口等价性：同一批输入分别调用新旧 read_many / read_head，比较 (rc, 计数, 字节)。
# 旧接口只回成功计数，按“只要返回 >=0 就算成功”折算成 ok 后与新接口的 ok 比较。
set -eu
BASE=${1:?usage: equiv_api.sh <baseline-dir>}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/results
mkdir -p "$OUT"

"$ROOT/tools/api_probe_old.sh" "$BASE" 2>/dev/null | grep '^CORE' > "$OUT/equiv_api.old.core.txt"
"$ROOT/tools/api_probe_new.sh" "$ROOT" 2>/dev/null > "$OUT/equiv_api.new.raw.txt"

python3 -I "$ROOT/tools/cmp_core.py" \
    "$OUT/equiv_api.old.core.txt" "$OUT/equiv_api.new.raw.txt" \
    "$OUT/equiv_api.contract_split.txt" | tee "$OUT/equiv_api.summary.txt"
