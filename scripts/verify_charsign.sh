#!/bin/sh
# charsign 查表修复验收：四份数据分开落到 artifacts/charsign/
#   01 全值域逐字节比   02 单次查表分位数   03 工具下越界检查   04 两个编译选项结果比对
set -u
cd "$(dirname "$0")/.."
OUT=artifacts/charsign
mkdir -p "$OUT"
TS=$(date -u +%Y-%m-%dT%H:%M:%SZ)

make MODE=plain all >/dev/null 2>&1 || exit 1
make MODE=asan  all >/dev/null 2>&1 || exit 1

PLAIN_ACCEPT=$(./build/plain/test_charsign_accept); PLAIN_ACCEPT_RC=$?
ASAN_ACCEPT=$(./build/asan/test_charsign_accept 2>&1); ASAN_ACCEPT_RC=$?
PLAIN_REPRO=$(./build/plain/test_charsign_repro 2>&1); PLAIN_REPRO_RC=$?
ASAN_REPRO=$(./build/asan/test_charsign_repro 2>&1); ASAN_REPRO_RC=$?
ASAN_ACCEPT_OOB=$(printf '%s' "$ASAN_ACCEPT" | grep -c 'AddressSanitizer:')
ASAN_REPRO_OOB=$(printf '%s' "$ASAN_REPRO" | grep -c 'ERROR: AddressSanitizer:')

# 01 全值域逐字节比（0..255，修复后查表结果必须与表一致）
{
  echo "# 01 全值域逐字节比  ($TS)"
  echo "# 对象: src/charsign.c table_lookup，表 256 项，table[i]=i*7-1000"
  echo "# 构建: MODE=plain"
  printf '%s\n' "$PLAIN_ACCEPT" | grep '^DOMAIN:'
} > "$OUT/01_domain_compare.txt"

# 02 单次查表分位数（批测法：每批 256 次覆盖全值域，批耗时均摊单次；上限 8ns 针对 plain 构建）
{
  echo "# 02 单次查表分位数  ($TS)"
  echo "# 方法: 20000 批 x 256 次/批，CLOCK_MONOTONIC_RAW，批均摊单次"
  echo "# plain（生产构建，判定 P99<=8ns）:"
  printf '%s\n' "$PLAIN_ACCEPT" | grep '^LATENCY:'
  echo "# asan（工具插桩，只记录不判定）:"
  printf '%s' "$ASAN_ACCEPT" | grep '^LATENCY:'
} > "$OUT/02_latency_quantiles.txt"

# 03 工具下的越界检查（MODE=asan，修复后越界次数必须为 0；带缺陷对照必须被工具直接报出）
{
  echo "# 03 工具下越界检查  ($TS)"
  echo "# 构建: MODE=asan (-fsanitize=address,undefined)"
  echo "fixed_accept_asan_reports=$ASAN_ACCEPT_OOB  (越界报告数，要求 0)"
  echo "fixed_accept_exit=$ASAN_ACCEPT_RC"
  echo "buggy_repro_asan_reports=$ASAN_REPRO_OOB  (带缺陷对照，要求 >=1，证明工具能直接报)"
  echo "buggy_repro_exit=$ASAN_REPRO_RC"
  echo "--- 带缺陷对照的 ASan 报告（前 6 行） ---"
  printf '%s\n' "$ASAN_REPRO" | grep -m6 -E 'ERROR: AddressSanitizer|READ of size|#[0-9] '
} > "$OUT/03_oob_tool_check.txt"

# 04 两个编译选项的结果比对（plain vs asan；越界的两种表现必须可区分）
{
  echo "# 04 两个编译选项结果比对  ($TS)"
  echo "# plain: 无插桩；asan: -fsanitize=address,undefined -fno-omit-frame-pointer"
  echo "== 修复后 table_lookup =="
  echo "plain: $(printf '%s' "$PLAIN_ACCEPT" | grep '^DOMAIN:')"
  echo "asan : $(printf '%s' "$ASAN_ACCEPT" | grep '^DOMAIN:')"
  echo "== 带缺陷 buggy_lookup 的越界表现（两种必须可区分） =="
  echo "plain(exit=$PLAIN_REPRO_RC): 静默读到表前面的变量，无报错:"
  printf '%s\n' "$PLAIN_REPRO" | sed 's/^/  /'
  echo "asan(exit=$ASAN_REPRO_RC): 检查工具直接报 heap-buffer-overflow 并中止:"
  printf '%s\n' "$ASAN_REPRO" | grep -m2 -E 'ERROR: AddressSanitizer|READ of size' | sed 's/^/  /'
} > "$OUT/04_build_modes_compare.txt"

echo "== 01 =="; cat "$OUT/01_domain_compare.txt"
echo "== 02 =="; cat "$OUT/02_latency_quantiles.txt"
echo "== 03 =="; cat "$OUT/03_oob_tool_check.txt"
echo "== 04 =="; cat "$OUT/04_build_modes_compare.txt"
