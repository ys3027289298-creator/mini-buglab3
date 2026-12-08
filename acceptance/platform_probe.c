/*
 * platform_probe.c —— 两平台结果比对的规范向量探针（修复后的显式位移编解码）。
 *
 * 同一份源码、同一份 src/bitfield.c，分别构建为：
 *   probe_fixed_x86_64        （原生小端 x86_64，gcc）
 *   probe_fixed_s390x_be      （clang 交叉编译的大端 s390x，qemu-user 运行）
 *
 * 输出是纯编解码向量（不含平台信息），两份转录必须逐字节相同。
 * 行格式：
 *   HDR8-PROBE schema=1
 *   PACK   ver=<0..15> type=<0..15> status=<0..2> byte=0x<hh>
 *   UNPACK byte=0x<hh> status=<0..2> ver=<0..15> type=<0..15>
 *   REJECT field=ver|type value=<u> other=<u> status=<1>
 *          out=0x<a5> untouched=<0|1>
 *   HDR8-PROBE DONE
 *
 * 全部 16x16 拼装、全部 256 字节拆解、逾宽拒绝都覆盖，正好对应数据集 3
 * 的规范向量集——两平台各跑一次，比结果就露。
 */
#include "bitfield.h"
#include "probe_common.h"

static void emit_pack_row(unsigned ver, unsigned type) {
    uint8_t byte = 0xCCu;
    hdr8_status_t st = hdr8_pack(ver, type, &byte);
    p_str("PACK ver=");
    p_u(ver);
    p_str(" type=");
    p_u(type);
    p_str(" status=");
    p_u((unsigned)st);
    p_str(" byte=0x");
    p_hex2(byte);
    p_nl();
}

static void emit_unpack_row(uint8_t byte) {
    unsigned ver = 0u;
    unsigned type = 0u;
    hdr8_status_t st = hdr8_unpack(byte, &ver, &type);
    p_str("UNPACK byte=0x");
    p_hex2(byte);
    p_str(" status=");
    p_u((unsigned)st);
    p_str(" ver=");
    p_u(ver);
    p_str(" type=");
    p_u(type);
    p_nl();
}

static void emit_reject_row(const char *field, unsigned value, unsigned other) {
    uint8_t out = 0xA5u; /* 哨兵：被拒绝的拼装不得改写它 */
    hdr8_status_t st;
    if (field[0] == 'v') {
        st = hdr8_pack(value, other, &out);
    } else {
        st = hdr8_pack(other, value, &out);
    }
    p_str("REJECT field=");
    p_str(field);
    p_str(" value=");
    p_u(value);
    p_str(" other=");
    p_u(other);
    p_str(" status=");
    p_u((unsigned)st);
    p_str(" out=0x");
    p_hex2(out);
    p_str(" untouched=");
    p_u(out == 0xA5u ? 1u : 0u);
    p_nl();
}

void _start(void) {
    /* 越界值：刚超界 16、常见边界、字节顶、跨字节、32 位顶 */
    static const unsigned bad_values[] = {
        16u, 17u, 18u, 31u, 32u, 33u, 63u, 64u,
        127u, 128u, 255u, 256u, 257u, 1024u, 4095u, 4096u,
        65535u, 65536u, 0x7fffffffu, 0xffffffffu
    };
    enum { BAD_N = sizeof(bad_values) / sizeof(bad_values[0]) };

    p_str("HDR8-PROBE schema=1\n");

    /* 全值域拼装：16x16 = 256 对 */
    for (unsigned ver = 0u; ver < 16u; ++ver) {
        for (unsigned type = 0u; type < 16u; ++type) {
            emit_pack_row(ver, type);
        }
    }

    /* 全部 256 个字节的拆解 */
    for (unsigned b = 0u; b < 256u; ++b) {
        emit_unpack_row((uint8_t)b);
    }

    /* 超宽拒绝：每个字段各自的越界值，另一字段给合法值 0 */
    for (unsigned i = 0u; i < BAD_N; ++i) {
        emit_reject_row("ver", bad_values[i], 0u);
        emit_reject_row("type", bad_values[i], 0u);
    }
    /* 两个字段同时超宽：ver=16, type=16 */
    emit_reject_row("ver", 16u, 16u);

    p_str("HDR8-PROBE DONE\n");
    PROBE_EXIT(0);
}
