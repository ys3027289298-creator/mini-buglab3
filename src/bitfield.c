#include "bitfield.h"

/*
 * 帧头编解码的唯一实现。
 *
 * 线格式固定为：高 4 位 = version，低 4 位 = type。
 * 不使用位域、不做内存拷贝解释；拼装和拆解两个方向都只做显式移位与掩码，
 * 移位量是编译期常量，操作数为无符号类型，因此在任何平台上行为一致。
 *
 * 拼装：((ver & 0x0F) << 4) | (type & 0x0F)
 * 拆解：ver = (b & 0xF0) >> 4,  type = (b & 0x0F) >> 0
 */

hdr8_status_t hdr8_pack(unsigned ver, unsigned type, uint8_t *out) {
    if (out == 0) {
        return HDR8_ERR_ARG;
    }

    /* 超宽必须拒绝：字段 > 4 位最大值时不能静默截断，
     * 否则 ver=16 会被掩码成 0、ver=17 会溢出污染相邻半字节。 */
    if (ver > HDR8_FIELD_MAX || type > HDR8_FIELD_MAX) {
        return HDR8_ERR_RANGE;
    }

    /* 检查通过后两字段都在 0..15，移位与或的结果必然 <= 0xFF；
     * 掩码仍保留，作为与线格式绑定的防御性表述。 */
    uint8_t byte = (uint8_t)(((ver & HDR8_FIELD_MAX) << HDR8_VER_SHIFT)
                           | ((type & HDR8_FIELD_MAX) << HDR8_TYPE_SHIFT));

    *out = byte;
    return HDR8_OK;
}

hdr8_status_t hdr8_unpack(uint8_t b, unsigned *ver, unsigned *type) {
    if (ver == 0 || type == 0) {
        return HDR8_ERR_ARG;
    }

    /* 与拼装严格互逆：先掩码取出各自半字节，再显式位移回低位。
     * 结果与字节在内存中的位域排布无关。 */
    *ver = (unsigned)((b & HDR8_VER_MASK) >> HDR8_VER_SHIFT);
    *type = (unsigned)((b & HDR8_TYPE_MASK) >> HDR8_TYPE_SHIFT);

    return HDR8_OK;
}
