/*
 * 跨平台取样器：同一份源码分别按不同平台（32/64 位、小端/大端、不同优化
 * 等级）各编译一份，把每对时间点的差值按固定文本格式写到标准输出，再由
 * 外壳把各份输出逐字节比对（验收 8：同一对时间点在两台机器上相同）。
 *
 * 输出概率与机器无关：随机数用自带的定长 xorshift，不用 rand()（各 libc
 * 序列不同）；整数转十进制手写，不用 printf（freestanding 目标没有 libc）。
 *
 * 链接时只带 src/timediff.c，因此目标一侧不依赖本仓库其它模块。
 */
#include <stdint.h>
#include "timediff.h"

#if defined(TD_FREESTANDING)
long td_write(long fd, const char *s, long n);
void td_exit(int code);
#define TD_PAIRS 200000
#else
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
long td_write(long fd, const char *s, long n) {
    long done = 0;
    while (done < n) {
        long w = (long)write((int)fd, s + done, (size_t)(n - done));
        if (w <= 0) break;
        done += w;
    }
    return done;
}
void td_exit(int code) { exit(code); }
#endif

static uint64_t td_rng = 0x243f6a8885a308d3ULL;
static uint64_t td_next(void) {
    td_rng ^= td_rng << 13;
    td_rng ^= td_rng >> 7;
    td_rng ^= td_rng << 17;
    return td_rng;
}

/*
 * 十进制输出：从 10^18 往下逐位用减法计数，最多 19 位，全程只有比较与
 * 减法，没有 64 位除法 —— s390x 等只剩 32 位除法的架构上不需要链接
 * 64 位除法的运行时内建函数。格式与 printf("%lld") 逐字一致。
 */
static long td_i64_to_dec(int64_t v, char *out) {
    static const uint64_t pw[] = {
        1000000000000000000ULL, 100000000000000000ULL, 10000000000000000ULL,
        1000000000000000ULL, 100000000000000ULL, 10000000000000ULL,
        1000000000000ULL, 100000000000ULL, 10000000000ULL, 1000000000ULL,
        100000000ULL, 10000000ULL, 1000000ULL, 100000ULL, 10000ULL,
        1000ULL, 100ULL, 10ULL, 1ULL,
    };
    const int npw = (int)(sizeof pw / sizeof pw[0]);
    uint64_t u;
    long k = 0;
    int started = 0;
    if (v < 0) {
        out[k++] = '-';
        u = (uint64_t)(-(v + 1)) + 1ULL;   /* 不用 -INT64_MIN，避免未定义行为 */
    } else {
        u = (uint64_t)v;
    }
    for (int i = 0; i < npw; i++) {
        int digit = 0;
        while (u >= pw[i] && digit < 9) { u -= pw[i]; digit++; }
        if (digit || started || i == npw - 1) {
            out[k++] = (char)('0' + digit);
            started = 1;
        }
    }
    return k;
}

/* 把一行写进 [*p, buf+cap)；返回下一行起点 */
static char *put_i64(char *p, int64_t v) { return p + td_i64_to_dec(v, p); }
static char *put_ch(char *p, char c) { *p = c; return p + 1; }

/*
 * 采样覆盖三类：同秒（截零缺陷）、跨一秒、反向跨一秒；秒值取 ±4e9
 * （约 ±127 年），任意一对的差都在 int64 纳秒范围内。
 * 每行固定为 "a_sec,a_nsec,b_sec,b_nsec,diff_ns,dur_sec,dur_nsec\n"。
 */
static char *td_line(char *p, int i) {
    tstamp_t a, b;
    tsdur_t d;
    a.sec = (int64_t)(td_next() % 8000000001ULL) - 4000000000LL;
    b.sec = (int64_t)(td_next() % 8000000001ULL) - 4000000000LL;
    a.nsec = (int32_t)(td_next() % 1000000000ULL);
    b.nsec = (int32_t)(td_next() % 1000000000ULL);
    if (i % 4 == 0) b.sec = a.sec;
    else if (i % 4 == 1) b.sec = a.sec + 1;
    else if (i % 4 == 2) b.sec = a.sec - 1;

    d = tstamp_diff(a, b);
    p = put_i64(p, a.sec);   p = put_ch(p, ',');
    p = put_i64(p, a.nsec);  p = put_ch(p, ',');
    p = put_i64(p, b.sec);   p = put_ch(p, ',');
    p = put_i64(p, b.nsec);  p = put_ch(p, ',');
    p = put_i64(p, tstamp_diff_ns(a, b)); p = put_ch(p, ',');
    p = put_i64(p, d.sec);   p = put_ch(p, ',');
    p = put_i64(p, d.nsec);  p = put_ch(p, '\n');
    return p;
}

/*
 * 每行最多约 115 字节；缓冲 2048 字节可装 16 行，满了整块写出。
 * 输出顺序只取决于 i，不依赖行内容宽度。
 */
long td_emit(int pairs) {
    char buf[2048];
    char *p = buf;
    long total = 0;
    for (int i = 0; i < pairs; i++) {
        if (p - buf > (long)sizeof buf - 128) {
            long len = p - buf;
            long w = td_write(1, buf, len);
            if (w <= 0) return -1;
            total += w;
            p = buf;
        }
        p = td_line(p, i);
    }
    if (p != buf) {
        long len = p - buf;
        long w = td_write(1, buf, len);
        if (w <= 0) return -1;
        total += w;
    }
    return total;
}

#if defined(TD_FREESTANDING)
void _start(void) { td_exit(td_emit(TD_PAIRS) >= 0 ? 0 : 1); }
#else
int main(int argc, char **argv) {
    int pairs = argc > 1 ? atoi(argv[1]) : 200000;
    if (td_emit(pairs) < 0) { fprintf(stderr, "td_emit: write failed\n"); return 1; }
    fprintf(stderr, "td_emit: %d pairs\n", pairs);
    return 0;
}
#endif
