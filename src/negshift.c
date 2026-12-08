#include "negshift.h"

uint16_t to_fixed(int x, int scale_bits) {
    /* 负数右移是实现定义的，且 scale_bits 可能到 32 */
    return (uint16_t)((x >> scale_bits) & 0xFFFF);
}

int from_fixed(uint16_t v, int scale_bits) {
    return (int)((uint32_t)v << scale_bits);
}
