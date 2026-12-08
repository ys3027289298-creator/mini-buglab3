#!/bin/sh
# 调用点清单：源码里所有直接 write/read 调用，以及 write_all/read_all 的调用方。
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
fail=0

echo "--- 1. direct write/read calls under src/ (only shortio.c allowed) ---"
out=$(grep -rnE '\b(write|read)\s*[(]' "$root/src" "$root/include" | grep -v 'shortio.c:')
if [ -n "$out" ]; then
    printf '%s\n' "$out"
    fail=1
else
    echo "none"
fi

echo "--- 2. production call sites (src/) ---"
grep -rnE '\b(write_all|read_all)\s*[(]' "$root/src" -r | grep -v 'src/shortio.c:' | sed 's/^/  /'
echo "--- 2b. test/bench call sites ---"
grep -rnE '\b(write_all|read_all)\s*[(]' "$root/tests" "$root/bench" \
    | grep -vE 'legacy_' | sed 's/^/  /'

echo "--- 3. shortio.c internal syscalls ---"
grep -nE '\b(write|read)\s*[(]' "$root/src/shortio.c" | sed 's/^/  /'

exit $fail
