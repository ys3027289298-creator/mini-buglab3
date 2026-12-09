#include "timediff.h"

/* 结果超出 int64 纳秒可表示范围时按方向饱和；调用方仍能看到正确的符号 */
static int64_t saturate(int negative) {
    return negative ? INT64_MIN : INT64_MAX;
}

int tstamp_cmp(tstamp_t a, tstamp_t b) {
    if (a.sec != b.sec) return a.sec < b.sec ? -1 : 1;
    if (a.nsec != b.nsec) return a.nsec < b.nsec ? -1 : 1;
    return 0;
}

/*
 * b.sec - a.sec，溢出时返回 0 并由 *neg 指出真实方向。
 * 不用 __builtin_sub_overflow：freestanding 交叉目标（s390x/i386）上它会
 * 退化成对 libgcc 的 __subvdi3 调用，而验收只链接自带的 free_builtins.c。
 */
static int sec_diff(int64_t b, int64_t a, int64_t *out, int *neg) {
    if (b >= 0 && a < 0 && b > INT64_MAX + a) { *neg = 0; return 0; }
    if (b < 0 && a > 0 && b < INT64_MIN + a) { *neg = 1; return 0; }
    *out = b - a;
    return 1;
}

/*
 * 关键点：先得到「整数秒差 + 秒内纳秒差」这一对带符号的量，再做一次
 * 借位，最后才乘 1e9。同一秒内（ds == 0）差值直接就是 dn，不会因为
 * 两侧各自整除而被截成 0；跨秒时 dn 为负，借位从 ds 里扣一个整秒，
 * 结果仍然精确。乘法前后各做一次溢出检查，超出 int64 纳秒范围
 * （约 ±292 年）时饱和，方向保持正确。
 */
int64_t tstamp_diff_ns(tstamp_t a, tstamp_t b) {
    int64_t ds, r;
    int neg = 0;

    if (tstamp_cmp(a, b) == 0) return 0;

    if (!sec_diff(b.sec, a.sec, &ds, &neg)) return saturate(neg);

    r = (int64_t)b.nsec - (int64_t)a.nsec;
    if (r < 0) {
        /* ds 已经是最小值，再借一个整秒必然越界；方向仍是负 */
        if (ds == INT64_MIN) return INT64_MIN;
        ds -= 1;
        r += TIMEDIFF_NS_PER_SEC;
    }
    if (ds == 0) return r;

    if (ds > 0) {
        /* 正数侧：ds <= INT64_MAX/1e9 时乘积不会越界 */
        uint64_t mag;
        if (ds > INT64_MAX / TIMEDIFF_NS_PER_SEC) return INT64_MAX;
        mag = (uint64_t)ds * (uint64_t)TIMEDIFF_NS_PER_SEC;
        if (mag > (uint64_t)INT64_MAX - (uint64_t)r) return INT64_MAX;
        return (int64_t)(mag + (uint64_t)r);
    } else {
        /* 负数侧：用无符号量值做乘法，避免 -INT64_MIN 的未定义行为 */
        uint64_t m;
        if (ds == INT64_MIN) return INT64_MIN;   /* |ds| = 2^63，必然越界 */
        m = (uint64_t)(-ds);
        if (m > (uint64_t)INT64_MAX / (uint64_t)TIMEDIFF_NS_PER_SEC + 1u)
            return INT64_MIN;
        {
            uint64_t mag = m * (uint64_t)TIMEDIFF_NS_PER_SEC - (uint64_t)r;
            /* 恰为 2^63 时也是不可表示（INT64_MIN 的绝对值大一） */
            if (mag > ((uint64_t)1 << 63)) return INT64_MIN;
            return -(int64_t)mag;
        }
    }
}

/*
 * 向下取整拆分：ns 为负时 C 的 / 和 % 向零截断、余数为负，把余数
 * 补一个整秒、商减一，就得到 timespec 约定（nsec 非负）。
 */
tsdur_t tstamp_diff(tstamp_t a, tstamp_t b) {
    int64_t ns = tstamp_diff_ns(a, b);
    int64_t s = ns / TIMEDIFF_NS_PER_SEC;
    int64_t r = ns % TIMEDIFF_NS_PER_SEC;
    tsdur_t d;
    if (r < 0) {
        r += TIMEDIFF_NS_PER_SEC;
        s -= 1;
    }
    d.sec = s;
    d.nsec = (int32_t)r;
    return d;
}

int tstamp_normalize(tstamp_t *t) {
    int64_t carry = t->nsec / INT64_C(1000000000);
    int64_t r = t->nsec % INT64_C(1000000000);
    int64_t sec;
    if (r < 0) {
        r += INT64_C(1000000000);
        carry -= 1;
    }
    if (carry > 0 && t->sec > INT64_MAX - carry) {
        t->sec = INT64_MAX;
        t->nsec = 0;
        return 0;
    }
    if (carry < 0 && t->sec < INT64_MIN - carry) {
        t->sec = INT64_MIN;
        t->nsec = 0;
        return 0;
    }
    sec = t->sec + carry;
    t->sec = sec;
    t->nsec = (int32_t)r;
    return 1;
}
