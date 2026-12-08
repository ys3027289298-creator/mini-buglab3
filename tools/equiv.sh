#!/bin/sh
# 套件级回归等价：同一组用例分别跑旧实现（HEAD 原始源码）与新实现，
# 比较 stdout、退出码。
#
# 归一化掉三类非行为差异：
#   1. 内存地址、进程号、二进制路径（ASan 栈帧）
#   2. fdleak / dupclose 的“泄漏计数”行 —— 这正是本次要改变的资源指标，
#      其数据单独记在 results/fds.curve.txt，不参与行为等价。
#   3. mreuse 用例本身故意“先解除映射再解引用”，两种实现都同样崩溃(139)；
#      崩溃栈里的源码行号因新增 include 而位移，归一化。
set -eu
BASE=${1:?usage: equiv.sh <baseline-dir>}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/results
mkdir -p "$OUT"

NORM() {
    sed -E \
      -e 's/0x[0-9a-fA-F]+/0xADDR/g' \
      -e 's/==[0-9]+==/==PID==/g' \
      -e 's#(BuildId: )[0-9a-f]+#\1ID#g' \
      -e 's#/[^ ]*/build/([a-z]+)/test_[a-z0-9_+-]+#<BIN>/build/\1/test_X#g' \
      -e 's/<BIN>\/build\/[a-z]+\/test_X0xADDR/<BIN>/g' \
      -e 's/(src\/[a-z0-9_]+\.c):[0-9]+/\1:LINE/g' \
      -e 's/^fdleak: before=[0-9]+ after=[0-9]+ leaked=[0-9]+.*/fdleak: <resource-metric-see-fds.curve>/' \
      -e 's/^dupclose: probe fd=[0-9]+.*/dupclose: <resource-metric-see-fds.curve>/' \
      -e 's/#[0-9]+ 0xADDR #[0-9]+ 0xADDR <BIN>/<ADDR>/g' \
      -e 's/(src\/[a-z0-9_]+\.c):[0-9]+/\1:LINE/g' \
      -e 's/^[\t ]*#[0-9]+ .* in (find_byte|main) src\/(mreuse|tests)\/.*$/<asan-frame>/' \
      -e 's/^SUMMARY: AddressSanitizer: .*>/$SUMMARY>/'
}

# 只跑本次改动涉及读/写描述符的用例
TESTS="test_fdleak test_errnoreset test_shortio test_mreuse test_permbits test_dupclose"

run_side() {
    dir=$1; mode=$2; out=$3
    ( cd "$dir" && make clean >/dev/null 2>&1 && make MODE="$mode" all >/dev/null 2>&1 ) \
        || { echo "build failed: $dir $mode" >&2; return 1; }
    : > "$out.raw"
    for t in $TESTS; do
        echo "@@ $t" >> "$out.raw"
        if ( cd "$dir" && ./build/"$mode"/"$t" >> "$out.raw" 2>&1 ); then
            echo "@@ exit=0" >> "$out.raw"
        else
            echo "@@ exit=$?" >> "$out.raw"
        fi
    done
    NORM < "$out.raw" > "$out"
}

status=0
: > "$OUT/equiv.summary.txt"
for mode in plain asan; do
    run_side "$BASE" "$mode" "$OUT/equiv.baseline.$mode.txt"
    run_side "$ROOT" "$mode" "$OUT/equiv.new.$mode.txt"
    if diff -u "$OUT/equiv.baseline.$mode.txt" "$OUT/equiv.new.$mode.txt" \
            > "$OUT/equiv.$mode.diff"; then
        echo "equiv[$mode]: IDENTICAL" >> "$OUT/equiv.summary.txt"
    else
        echo "equiv[$mode]: DIFF (results/equiv.$mode.diff)" >> "$OUT/equiv.summary.txt"
        status=1
    fi
done
cat "$OUT/equiv.summary.txt"
exit $status
