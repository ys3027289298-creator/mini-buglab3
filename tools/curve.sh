#!/bin/sh
# 十万次批读描述符曲线，旧/新各一份，写入同一 CSV 便于对照。
# 判定：新实现末次采样接近起点（常驻 <= 200）且不随迭代增长；旧实现按原样记录（会增长）。
set -eu
BASE=${1:?usage: curve.sh <baseline-dir> <csv> <summary>}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CSV=${2:?}
SUMMARY=${3:?}

( cd "$BASE" && cc -O2 -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude \
    -c src/fdleak.c -o /tmp/curve_old_fdleak.o )
cc -O2 -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$BASE/include" \
   "$ROOT/tools/bench_fdcurve.c" /tmp/curve_old_fdleak.o -o /tmp/curve_old

( cd "$ROOT" && make MODE=plain all >/dev/null 2>&1 )
cc -O2 -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -I"$ROOT/include" -DNEW_API \
   "$ROOT/tools/bench_fdcurve.c" "$ROOT/build/plain/fdleak.o" "$ROOT/build/plain/fdlife.o" \
   -lpthread -o /tmp/curve_new

# 两次运行用同一目录（文件已预建），避免把创建文件的开销记进曲线
/tmp/curve_old /tmp/buglab_curve > /tmp/curve_old.txt
/tmp/curve_new /tmp/buglab_curve > /tmp/curve_new.txt

{
echo "impl,iter,fds,handles"
awk -F, '/^[0-9]+,[0-9]+,/ {print "old,"$0}' /tmp/curve_old.txt
awk -F, '/^[0-9]+,[0-9]+,/ {print "new,"$0}' /tmp/curve_new.txt
} > "$CSV"

old_end=$(grep '^start_fds' /tmp/curve_old.txt | sed -E 's/.*start_fds=([0-9]+) end_fds=([0-9]+).*/\1 \2/')
new_end=$(grep '^start_fds' /tmp/curve_new.txt | sed -E 's/.*start_fds=([0-9]+) end_fds=([0-9]+).*/\1 \2/')
new_meta=$(grep '^capacity' /tmp/curve_new.txt)

{
echo "old: start_end_fds = $old_end"
echo "new: start_end_fds = $new_end"
echo "new: $new_meta"
new_start=$(echo "$new_end" | cut -d' ' -f1)
new_finish=$(echo "$new_end" | cut -d' ' -f2)
cap=$(echo "$new_meta" | sed -E 's/capacity=([0-9]+).*/\1/')
echo "criterion: new_end_fds <= 200 : $( [ "$new_finish" -le 200 ] && echo PASS || echo FAIL )"
echo "criterion: new_end_fds == start_fds (+/-2) : $( [ "$((new_finish - new_start))" -le 2 ] && [ "$((new_start - new_finish))" -le 2 ] && echo PASS || echo FAIL )"
echo "criterion: new_end_fds < capacity + 8 (不随迭代增长) : $( [ "$new_finish" -lt "$((cap + 8))" ] && echo PASS || echo FAIL )"
# 增长检验：剔除首次采样，末 10 次采样的最大值与最小值之差应很小
tail_growth=$(awk -F, '$1=="new" {print $3}' "$CSV" | tail -10 | awk 'NR==1{mn=$1;mx=$1} {if($1<mn)mn=$1;if($1>mx)mx=$1} END{print mx-mn}')
echo "criterion: 末 10 次采样极差 <= 4 : $( [ "${tail_growth:-999}" -le 4 ] && echo PASS || echo FAIL ) (range=$tail_growth)"
} > "$SUMMARY"
cat "$SUMMARY"
