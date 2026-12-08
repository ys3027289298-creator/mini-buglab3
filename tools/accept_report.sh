#!/bin/sh
# 四份验收分开测、分开记，不合账。
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
bin="$root/build/${1:-plain}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "=== A. 1 MiB full write to disk, byte-for-byte compare"
"$bin/test_shortio_disk" > "$tmp/a.txt" 2>&1; a_rc=$?
cat "$tmp/a.txt"

echo "=== B. short write constructed via non-blocking pipe (+ short read / EINTR)"
"$bin/test_shortio" > "$tmp/b.txt" 2>&1; b_rc=$?
cat "$tmp/b.txt"
"$bin/test_shortio_eintr" > "$tmp/b2.txt" 2>&1; b2_rc=$?
cat "$tmp/b2.txt"

echo "=== C. six call sites migration list"
"$root/tools/audit_calls.sh" > "$tmp/c.txt" 2>&1; c_rc=$?
cat "$tmp/c.txt"

echo "=== D. 10000-round export bench, legacy vs write_all, two processes"
"$bin/bench_export" legacy /tmp/buglab3_bench_legacy 10000 > "$tmp/dl.txt" 2>&1; dl_rc=$?
"$bin/bench_export" write_all /tmp/buglab3_bench_new 10000 > "$tmp/dn.txt" 2>&1; dn_rc=$?
cat "$tmp/dl.txt" "$tmp/dn.txt"

echo
echo "=== verdict (one line per acceptance item)"
printf 'A 1MiB-disk:        %s (exit %d)\n' "$([ $a_rc -eq 0 ] && echo PASS || echo FAIL)" $a_rc
printf 'B short-write-pipe: %s (exit %d)\n' "$([ $b_rc -eq 0 ] && echo PASS || echo FAIL)" $b_rc
printf 'B2 EINTR-retry:     %s (exit %d)\n' "$([ $b2_rc -eq 0 ] && echo PASS || echo FAIL)" $b2_rc
printf 'C call-sites:       %s (exit %d)\n' "$([ $c_rc -eq 0 ] && echo PASS || echo FAIL)" $c_rc
printf 'D bench:            %s (exit %d/%d)\n' "$([ $dl_rc -eq 0 ] && [ $dn_rc -eq 0 ] && echo PASS || echo FAIL)" $dl_rc $dn_rc

[ $a_rc -eq 0 ] && [ $b_rc -eq 0 ] && [ $b2_rc -eq 0 ] && [ $c_rc -eq 0 ] && [ $dl_rc -eq 0 ] && [ $dn_rc -eq 0 ]
