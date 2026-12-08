/*
 * legacy_probe.c —— 修复前位域实现的跨平台对照探针（对照组，非验收实现）。
 *
 * 编译 acceptance/legacy/bitfield.{h,c}（git HEAD 中原始缺陷代码）：
 *   - 旧 pack 本身是显式移位 (ver<<4)|type，两平台字节一致；
 *   - 旧 unpack 通过 hdr8_t 位域 + memcpy 读取，字段排布由 ABI 决定：
 *       小端 GCC/x86_64：先声明的 ver 占低半字节 -> 两字段对调；
 *       大端 clang/s390x：先声明的 ver 占高半字节 -> 恰好与拼装一致。
 *
 * 两份转录在 UNPACK 行上应出现大量分歧，用来证明“两平台结果不一样”
 * 这个协议缺陷真实存在；修复后的 platform_probe 转录则必须逐字节相同。
 */
#include "legacy/bitfield.h"
#include "probe_common.h"

void _start(void) {
    p_str("LEGACY-PROBE schema=1\n");

    for (unsigned ver = 0u; ver < 16u; ++ver) {
        for (unsigned type = 0u; type < 16u; ++type) {
            uint8_t byte = hdr8_pack(ver, type);
            p_str("LEGACYPACK ver=");
            p_u(ver);
            p_str(" type=");
            p_u(type);
            p_str(" byte=0x");
            p_hex2(byte);
            p_nl();
        }
    }

    for (unsigned b = 0u; b < 256u; ++b) {
        unsigned ver = 0u;
        unsigned type = 0u;
        hdr8_unpack((uint8_t)b, &ver, &type);
        p_str("LEGACYUNPACK byte=0x");
        p_hex2((unsigned)b);
        p_str(" ver=");
        p_u(ver);
        p_str(" type=");
        p_u(type);
        p_nl();
    }

    p_str("LEGACY-PROBE DONE\n");
    PROBE_EXIT(0);
}
