#include "castsigned.h"

int32_t to_signed(uint32_t v) {
    /* 超过 INT32_MAX 的值转成有符号是实现定义的 */
    return (int32_t)v;
}

int add_overflow(uint32_t a, uint32_t b) {
    /* 无符号相加永远不会溢出，这个判断恒假 */
    return (a + b) < a;
}
