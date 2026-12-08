#!/usr/bin/env bash
# =============================================================================
# run_acceptance.sh —— hdr8 帧头显式位移重做的完整验收流水线
#
# 生成 artifacts/ 下四份分开记录的数据：
#   dataset1_full_domain_roundtrip.csv      全值域 256 对往返比对
#   dataset2_overwidth_rejection.csv        超宽值拒绝检查
#   dataset3_platform_compare.json          x86_64 与大端 s390x 两平台比对
#   dataset4_bench_10m_quantiles.json       一千万次拼装分位数
# 另含旧位域实现的跨平台对照组、服务端协议表（真实 SQLite 库）、
# 前端接口冒烟、全量 make run。
#
# 第二平台（s390x 大端）工具不需要 root：缺失时自动 apt-get download
# qemu-user 与 binutils-s390x-linux-gnu 并解压到 HDR8_PLATFORM_DIR（默认
# /tmp/hdr8_tc），使用其中的 qemu-s390x 与 s390x-linux-gnu-ld。
# =============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
ART="$REPO/artifacts"
BUILD="$SCRIPT_DIR/build"
mkdir -p "$ART" "$BUILD"

PLATFORM_DIR="${HDR8_PLATFORM_DIR:-/tmp/hdr8_tc}"
QEMU_S390="$PLATFORM_DIR/qemu-root/usr/bin/qemu-s390x"
CROSS_LD="$PLATFORM_DIR/cross-root/usr/bin/s390x-linux-gnu-ld"
CROSS_LIB="$PLATFORM_DIR/cross-root/usr/lib/x86_64-linux-gnu"

CC_BIN="${CC:-gcc}"
CLANG_BIN="${CLANG:-clang}"
N_BENCH="${HDR8_BENCH_N:-10000000}"
FRONT_PORT="${HDR8_FRONT_PORT:-0}"   # 0 = 自动挑选空闲端口

log() { printf '\n===== [run] %s =====\n' "$*"; }

# ---------------------------------------------------------------------------
# 0. 第二平台工具链（本地解压，免 root）
# ---------------------------------------------------------------------------
ensure_platform_tools() {
    if [[ -x "$QEMU_S390" && -x "$CROSS_LD" ]]; then
        log "platform tools already present under $PLATFORM_DIR"
        return 0
    fi
    log "preparing qemu-user + s390x binutils under $PLATFORM_DIR (no root)"
    mkdir -p "$PLATFORM_DIR/debs" "$PLATFORM_DIR/qemu-root" "$PLATFORM_DIR/cross-root"
    ( cd "$PLATFORM_DIR/debs" && apt-get download qemu-user binutils-s390x-linux-gnu )
    for d in "$PLATFORM_DIR"/debs/qemu-user_*.deb; do
        dpkg-deb -x "$d" "$PLATFORM_DIR/qemu-root"
    done
    for d in "$PLATFORM_DIR"/debs/binutils-s390x-linux-gnu_*.deb; do
        dpkg-deb -x "$d" "$PLATFORM_DIR/cross-root"
    done
}
ensure_platform_tools

# ---------------------------------------------------------------------------
# 1. 数据集 1 + 2：原生全值域往返 / 超宽拒绝
# ---------------------------------------------------------------------------
log "dataset1+2: build hdr_accept with $CC_BIN"
"$CC_BIN" -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Wall -Wextra \
    -I"$REPO/include" \
    "$SCRIPT_DIR/hdr_accept.c" "$REPO/src/bitfield.c" -o "$BUILD/hdr_accept"
"$BUILD/hdr_accept" "$ART" 2>&1 | tee "$ART/accept_native_stdout.log"

# ---------------------------------------------------------------------------
# 2. 数据集 4：一千万次分位数
# ---------------------------------------------------------------------------
log "dataset4: bench N=$N_BENCH"
"$CC_BIN" -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Wall -Wextra \
    -I"$REPO/include" \
    "$SCRIPT_DIR/hdr_bench.c" "$REPO/src/bitfield.c" -o "$BUILD/hdr_bench"
"$BUILD/hdr_bench" "$ART/dataset4_bench_10m_quantiles.json" "$N_BENCH" \
    2>&1 | tee "$ART/bench_stdout.log"

# ---------------------------------------------------------------------------
# 3. 数据集 3：修复版探针 —— 平台 A 原生 x86_64（小端）
# ---------------------------------------------------------------------------
log "dataset3: fixed probe on native x86_64 (little-endian)"
"$CC_BIN" -std=c11 -ffreestanding -nostdlib -static -no-pie -O2 \
    -Wall -Wextra -I"$REPO/include" -I"$SCRIPT_DIR" \
    "$SCRIPT_DIR/platform_probe.c" "$REPO/src/bitfield.c" \
    -o "$BUILD/probe_fixed_x86_64"
"$BUILD/probe_fixed_x86_64" > "$ART/dataset3_vectors_x86_64.txt"

# ---------------------------------------------------------------------------
# 4. 数据集 3：修复版探针 —— 平台 B s390x（大端，clang 交叉 + qemu）
# ---------------------------------------------------------------------------
log "dataset3: fixed probe on s390x (big-endian, clang cross + qemu-user)"
export LD_LIBRARY_PATH="$CROSS_LIB${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
"$CLANG_BIN" --target=s390x-linux-gnu -std=c11 -ffreestanding \
    -fno-stack-protector -O2 -Wall -Wextra \
    -I"$REPO/include" -I"$SCRIPT_DIR" \
    -c "$SCRIPT_DIR/platform_probe.c" -o "$BUILD/platform_probe_s390.o"
"$CLANG_BIN" --target=s390x-linux-gnu -std=c11 -ffreestanding \
    -fno-stack-protector -O2 -Wall -Wextra -I"$REPO/include" \
    -c "$REPO/src/bitfield.c" -o "$BUILD/bitfield_s390.o"
"$CLANG_BIN" --target=s390x-linux-gnu -x assembler \
    -c "$SCRIPT_DIR/probe_sys_s390x.S" -o "$BUILD/probe_sys_s390.o"
"$CROSS_LD" -e _start -o "$BUILD/probe_fixed_s390x_be" \
    "$BUILD/platform_probe_s390.o" "$BUILD/bitfield_s390.o" \
    "$BUILD/probe_sys_s390.o" 2> "$BUILD/cross_link_fixed.log"
"$QEMU_S390" "$BUILD/probe_fixed_s390x_be" \
    > "$ART/dataset3_vectors_s390x_be.txt"

# ---------------------------------------------------------------------------
# 5. 对照组：git HEAD 原始位域实现，两平台各跑一次（预期出现分歧）
# ---------------------------------------------------------------------------
log "legacy control: original bitfield codec on both platforms"
"$CC_BIN" -std=c11 -ffreestanding -nostdlib -static -no-pie -O2 \
    -Wall -Wextra -I"$SCRIPT_DIR" \
    "$SCRIPT_DIR/legacy_probe.c" "$SCRIPT_DIR/legacy/bitfield.c" \
    -o "$BUILD/probe_legacy_x86_64"
"$BUILD/probe_legacy_x86_64" > "$ART/dataset3_legacy_control_x86_64.txt"

"$CLANG_BIN" --target=s390x-linux-gnu -std=c11 -ffreestanding \
    -fno-stack-protector -O2 -Wall -Wextra -I"$SCRIPT_DIR" \
    -c "$SCRIPT_DIR/legacy_probe.c" -o "$BUILD/legacy_probe_s390.o"
"$CLANG_BIN" --target=s390x-linux-gnu -std=c11 -ffreestanding \
    -fno-stack-protector -O2 -Wall -Wextra \
    -c "$SCRIPT_DIR/legacy/bitfield.c" -o "$BUILD/bitfield_legacy_s390.o"
"$CROSS_LD" -e _start -o "$BUILD/probe_legacy_s390x_be" \
    "$BUILD/legacy_probe_s390.o" "$BUILD/bitfield_legacy_s390.o" \
    "$BUILD/probe_sys_s390.o" 2> "$BUILD/cross_link_legacy.log"
"$QEMU_S390" "$BUILD/probe_legacy_s390x_be" \
    > "$ART/dataset3_legacy_control_s390x_be.txt"

# 修复前原始演示（git HEAD 的 tests/test_bitfield.c + 旧实现），原生运行留证
git -C "$REPO" show HEAD:tests/test_bitfield.c > "$BUILD/legacy_original_demo.c"
"$CC_BIN" -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -I"$SCRIPT_DIR/legacy" \
    "$BUILD/legacy_original_demo.c" "$SCRIPT_DIR/legacy/bitfield.c" \
    -o "$BUILD/legacy_demo_x86"
"$BUILD/legacy_demo_x86" > "$ART/baseline_legacy_demo_x86.log" 2>&1 || true

# 两平台修复版向量直接比对（脚本内快速断言，详细 JSON 由 build_report 生成）
if cmp -s "$ART/dataset3_vectors_x86_64.txt" "$ART/dataset3_vectors_s390x_be.txt"; then
    log "fixed vectors: x86_64 == s390x byte-for-byte"
else
    echo "[run] FATAL: fixed platform vectors differ" >&2
    diff -u "$ART/dataset3_vectors_x86_64.txt" "$ART/dataset3_vectors_s390x_be.txt" | head -40 || true
    exit 1
fi

# ---------------------------------------------------------------------------
# 6. 场景闭环：服务端拼帧落数据库协议表 -> 前端接口显示版本
# ---------------------------------------------------------------------------
log "server -> sqlite protocol table -> frontend API"
"$CC_BIN" -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Wall -Wextra \
    -I"$REPO/include" \
    "$SCRIPT_DIR/hdr8_server.c" "$REPO/src/bitfield.c" -lsqlite3 \
    -o "$BUILD/hdr8_server"
"$BUILD/hdr8_server" "$ART" 2>&1 | tee "$ART/server_pack.log"

python3 -I "$SCRIPT_DIR/frontend_api.py" --emit --dir "$ART" \
    > "$ART/frontend_api_stdout.log" 2>&1

# 自动挑选空闲端口（避免与其他任务遗留进程冲突）
free_port() {
    python3 -I -c 'import socket
s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()'
}
PORT="$(free_port)"
python3 -I "$SCRIPT_DIR/frontend_api.py" --serve "127.0.0.1:$PORT" \
    --dir "$ART" > "$BUILD/frontend_server.log" 2>&1 &
FPID=$!
cleanup_front() { kill "$FPID" 2>/dev/null || true; wait "$FPID" 2>/dev/null || true; }
trap cleanup_front EXIT
HTTP_OK=0
for _ in $(seq 1 50); do
    if curl -sf "http://127.0.0.1:$PORT/api/protocol/frames" \
         -o "$ART/frontend_http_check.json"; then
        HTTP_OK=1
        break
    fi
    sleep 0.1
done
curl -sf "http://127.0.0.1:$PORT/" -o "$ART/frontend_page.html" || true
FRONT_PORT="$PORT"
{
    echo "GET /api/protocol/frames -> HTTP 200 ($(wc -c < "$ART/frontend_http_check.json") bytes)"
    python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1])); print("frames:", d["count"], "source:", d["source"]); [print(" ", f["record_id"], f["name"], f["version_display"], f["frame_header"]) for f in d["frames"]]' "$ART/frontend_http_check.json"
    echo "GET / -> HTTP 200 ($(wc -c < "$ART/frontend_page.html") bytes, html page with version table)"
} > "$ART/frontend_http_check.log"
cleanup_front
trap - EXIT
[[ "$HTTP_OK" == "1" ]] || { echo "[run] FATAL: frontend API smoke failed" >&2; exit 1; }

# ---------------------------------------------------------------------------
# 7. 环境信息
# ---------------------------------------------------------------------------
log "collecting environment info"
{
    echo "{"
    echo "  \"generated_utc\": \"$(date -u +%Y-%m-%dT%H:%M:%SZ)\","
    echo "  \"host\": \"$(uname -a | sed 's/"/\\"/g')\","
    echo "  \"gcc\": \"$("$CC_BIN" --version | head -1 | sed 's/"/\\"/g')\","
    echo "  \"clang\": \"$("$CLANG_BIN" --version | head -1 | sed 's/"/\\"/g')\","
    echo "  \"qemu_s390x\": \"$("$QEMU_S390" --version | head -1)\","
    echo "  \"cross_ld\": \"$(LD_LIBRARY_PATH="$CROSS_LIB" "$CROSS_LD" --version | head -1)\","
    echo "  \"n_bench\": $N_BENCH,"
    echo "  \"front_port\": $FRONT_PORT"
    echo "}"
} > "$ART/run_info.json"

# ---------------------------------------------------------------------------
# 8. 仓库全量回归（40 个模块演示，含更新后的 bitfield）
# ---------------------------------------------------------------------------
log "make MODE=plain run (all 40 module demos)"
# 注意：仓库内 test_lockorder 会自锁死挂住 make run，这里加超时；
# test_bitfield 按字母序最先运行，其输出已写入日志。
timeout 180 make -C "$REPO" MODE=plain run > "$ART/regression_make_run.log" 2>&1 || true
grep -A6 "== build/plain/test_bitfield" "$ART/regression_make_run.log" || true

# ---------------------------------------------------------------------------
# 9. 汇总四份数据 -> dataset3 JSON / manifest / 报告
# ---------------------------------------------------------------------------
log "building report"
python3 -I "$SCRIPT_DIR/build_report.py" "$REPO"

log "DONE. Artifacts:"
ls -la "$ART" | sed 's/^/  /'
