#!/usr/bin/env bash
# 四份验收分开记录：
#   artifacts/verify/01_roundtrip.txt  全值域往返
#   artifacts/verify/02_cross_platform.txt + *.bin  两平台字节比对
#   artifacts/verify/03_protocol.txt   四字节顺序协议表
#   artifacts/verify/04_latency.txt    单次编码分位数
set -u
cd "$(dirname "$0")/.."
ROOT=$PWD
OUT=$ROOT/artifacts/verify
mkdir -p "$OUT/build"

QEMU=${QEMU_S390X:-/tmp/tools/qroot/usr/bin/qemu-s390x-static}
LLD=${LLD_PATH:-/tmp/tools/lroot/usr/lib/llvm-18/bin/ld.lld}
CLANG_RES=$(clang --print-resource-dir 2>/dev/null)
CC=${CC:-gcc}
CFLAGS="-O2 -std=c11 -Wall -Wextra -Iinclude"
# s390x freestanding：只许用 clang 自带头，不许碰宿主 glibc 头
BE_CFLAGS="--target=s390x-linux-gnu -D__FREESTANDING_EMIT__ -ffreestanding \
 -nostdlib -nostdinc --sysroot=/nonexistent -isystem $CLANG_RES/include \
 -static --ld-path=$LLD -O2 -std=c11 -Wall -Wextra -Iinclude"

fail=0
report() { # name rc
    if [ "$2" -eq 0 ]; then echo "[$1] PASS"; else echo "[$1] FAIL (rc=$2)"; fail=1; fi
}

echo "== 验收1: 全值域往返比对（2^32，正向+反向）"
$CC $CFLAGS verify/roundtrip.c src/endian.c -o "$OUT/build/roundtrip"
VERIFY_OUT="$OUT/01_roundtrip.txt" "$OUT/build/roundtrip"
report "roundtrip" $?
cat "$OUT/01_roundtrip.txt"

echo "== 验收3: 四字节顺序协议表核对"
$CC $CFLAGS verify/protocol.c src/endian.c -o "$OUT/build/protocol"
VERIFY_OUT="$OUT/03_protocol.txt" "$OUT/build/protocol"
report "protocol" $?
head -6 "$OUT/03_protocol.txt"

echo "== 验收2: 两平台字节比对（x86_64-LE vs s390x-BE）"
$CC $CFLAGS verify/cross_emit.c src/endian.c -o "$OUT/build/cross_emit_x86"
"$OUT/build/cross_emit_x86" > "$OUT/02_bytes_x86_64_le.bin"
xrc=$?
if [ -x "$QEMU" ] && [ -x "$LLD" ] && clang --target=s390x-linux-gnu --version >/dev/null 2>&1 && [ -n "$CLANG_RES" ]; then
    if ! clang $BE_CFLAGS \
        verify/cross_emit.c src/endian.c -o "$OUT/build/cross_emit_s390x"; then
        echo "s390x 交叉编译失败" > "$OUT/02_cross_platform.txt"
        report "cross-platform" 1
    else
    "$QEMU" "$OUT/build/cross_emit_s390x" > "$OUT/02_bytes_s390x_be.bin"
    src=$?
    {
        echo "验收2 两平台字节比对"
        echo "平台A: x86_64 little-endian (本机 gcc 编译)"
        echo "平台B: s390x big-endian (clang 交叉编译, qemu-s390x 运行)"
        echo "样本数: $(stat -c%s "$OUT/02_bytes_x86_64_le.bin" | awk '{print $1/4}') 个 uint32, 每平台 $(stat -c%s "$OUT/02_bytes_x86_64_le.bin") 字节"
        echo "sha256(x86_64): $(sha256sum "$OUT/02_bytes_x86_64_le.bin" | cut -d' ' -f1)"
        echo "sha256(s390x) : $(sha256sum "$OUT/02_bytes_s390x_be.bin" | cut -d' ' -f1)"
        if cmp -s "$OUT/02_bytes_x86_64_le.bin" "$OUT/02_bytes_s390x_be.bin"; then
            echo "逐字节 cmp: 完全相同"
            echo "结论: PASS"
            crc=0
        else
            echo "逐字节 cmp: 存在差异"
            echo "结论: FAIL"
            crc=1
        fi
        echo "s390x 运行退出码: $src"
    } > "$OUT/02_cross_platform.txt"
    [ $xrc -ne 0 ] && crc=1
    report "cross-platform" $crc
    cat "$OUT/02_cross_platform.txt"
    fi
else
    echo "缺少 qemu-s390x/lld，跳过真实大端执行" > "$OUT/02_cross_platform.txt"
    report "cross-platform" 2
fi

echo "== 验收4: 单次编码延迟分位数（1000 万次）"
# 独立编译 endian.c，阻止 put_be32 被内联进测量循环
$CC $CFLAGS -c src/endian.c -o "$OUT/build/endian_nolib.o"
$CC $CFLAGS verify/latency.c "$OUT/build/endian_nolib.o" -o "$OUT/build/latency"
VERIFY_OUT="$OUT/04_latency.txt" "$OUT/build/latency"
report "latency" $?
cat "$OUT/04_latency.txt"

echo
echo "== 附: 旧实现根因演示（不参与验收判定）"
DEMO="$OUT/05_rootcause_demo.txt"
{
    echo "旧实现 put=memcpy 整数内存布局 / get=大端手工拼，规则相反"
    echo "--- 小端 x86_64 上旧实现 ---"
    $CC $CFLAGS verify/old_impl_demo.c -o "$OUT/build/old_demo_x86"
    "$OUT/build/old_demo_x86"
} > "$DEMO"
if [ -x "$QEMU" ] && [ -x "$LLD" ] && [ -n "$CLANG_RES" ]; then
    clang $BE_CFLAGS verify/old_impl_demo.c -o "$OUT/build/old_demo_s390x"
    {
        echo "--- 大端 s390x 上旧实现写出的线上字节(hex) ---"
        "$QEMU" "$OUT/build/old_demo_s390x" | xxd
        echo "--- 新实现在大端 s390x 上同样三值(hex) ---"
        cat > "$OUT/build/new_demo.c" <<'CEOF'
#include <stdint.h>
#include "endian.h"
static long sc3(long nr,long a,long b,long c){
  register long r1 __asm__("1")=nr; register long r2 __asm__("2")=a;
  register long r3 __asm__("3")=b; register long r4 __asm__("4")=c;
  __asm__ volatile("svc 0":"+r"(r2):"r"(r1),"r"(r3),"r"(r4):"memory"); return r2;}
static unsigned char o[16];
void _start(void){
  uint32_t v[3]={0x01020304u,0xdeadbeefu,0x12345678u};
  for(int i=0;i<3;i++) put_be32(o+i*4,v[i]);
  long n=12,off=0;
  while(n>0){long w=sc3(4,1,(long)(o+off),n);n-=w;off+=w;}
  sc3(1,0,0,0); __builtin_unreachable();
}
CEOF
        clang $BE_CFLAGS "$OUT/build/new_demo.c" src/endian.c -o "$OUT/build/new_demo_s390x"
        "$QEMU" "$OUT/build/new_demo_s390x" | xxd
    } >> "$DEMO"
fi
cat "$DEMO"

echo
if [ $fail -eq 0 ]; then echo "全部验收: PASS"; else echo "存在失败项: FAIL"; fi
exit $fail
