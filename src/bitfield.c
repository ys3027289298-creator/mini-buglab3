#include "bitfield.h"

uint8_t hdr8_pack(unsigned ver, unsigned type) {
    /* 按声明的高低位拼装，实际位域在内存里的顺序与之相反 */
    return (uint8_t)((ver << 4) | (type & 0xFu));
}

void hdr8_unpack(uint8_t b, unsigned *ver, unsigned *type) {
    hdr8_t h;
    __builtin_memcpy(&h, &b, 1);
    *ver = h.ver;
    *type = h.type;
}
