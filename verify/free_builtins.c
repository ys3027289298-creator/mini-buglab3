/*
 * 仅供无 libc 的交叉目标链接：s390x（以及其它没有 64 位除法指令的架构）
 * 把 int64 的 / 与 % 编译成 __divdi3 / __udivdi3 / __moddi3 / __umoddi3
 * 的调用，这些内建函数通常随 libgcc 提供。这里用逐位长除法实现，
 * 只依赖移位和减法，因此不会再递归调用这些函数本身。
 *
 * 只编译进 TD_FREESTANDING 的目标，不进入主库、也不参与验收判定。
 */
typedef unsigned long long u64;
typedef long long i64;

u64 __udivdi3(u64 n, u64 d) {
    u64 q = 0, r = 0;
    if (d == 0) return 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1ULL);
        if (r >= d) { r -= d; q |= 1ULL << i; }
    }
    return q;
}

u64 __umoddi3(u64 n, u64 d) {
    u64 r = 0;
    if (d == 0) return 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1ULL);
        if (r >= d) r -= d;
    }
    return r;
}

i64 __divdi3(i64 n, i64 d) {
    u64 un = n < 0 ? (u64)(-(n + 1)) + 1ULL : (u64)n;
    u64 ud = d < 0 ? (u64)(-(d + 1)) + 1ULL : (u64)d;
    u64 q = __udivdi3(un, ud);
    return (n < 0) != (d < 0) ? -(i64)q : (i64)q;
}

i64 __moddi3(i64 n, i64 d) {
    u64 un = n < 0 ? (u64)(-(n + 1)) + 1ULL : (u64)n;
    u64 ud = d < 0 ? (u64)(-(d + 1)) + 1ULL : (u64)d;
    u64 r = __umoddi3(un, ud);
    return n < 0 ? -(i64)r : (i64)r;
}
