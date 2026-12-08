#include "endian.h"

void put_be32(uint8_t *out, uint32_t v) {
    /* 直接把整数按内存布局拷出去，在小端机器上得到的是小端 */
    __builtin_memcpy(out, &v, 4);
}

uint32_t get_be32(const uint8_t *in) {
    /* 读的时候按大端手工拼 */
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8) | (uint32_t)in[3];
}
