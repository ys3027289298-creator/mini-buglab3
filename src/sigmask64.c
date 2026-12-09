#include "sigmask64.h"

/* 先校验范围再移位：1..64 之外一律失败。
 * 用 1ULL 而不是 1，避免 32 位 int 移位溢出；
 * 范围检查保证移位计数落在 0..63，不会回绕到低位。 */
int sm64_block(uint64_t *mask, int no) {
    if (no < 1 || no > 64) return -1;
    *mask |= 1ULL << (no - 1);
    return 0;
}

int sm64_unblock(uint64_t *mask, int no) {
    if (no < 1 || no > 64) return -1;
    *mask &= ~(1ULL << (no - 1));
    return 0;
}

int sm64_is_blocked(uint64_t mask, int no) {
    if (no < 1 || no > 64) return 0;
    return (int)((mask >> (no - 1)) & 1ULL);
}
