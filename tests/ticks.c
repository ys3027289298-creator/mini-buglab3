#include "ticks.h"

#include <time.h>

#if defined(__x86_64__) || defined(__i386__)
#include <x86intrin.h>
#define TICKS_HAVE_TSC 1
#else
#define TICKS_HAVE_TSC 0
#endif

uint64_t ticks_now(void) {
#if TICKS_HAVE_TSC
    unsigned int aux;
    return __rdtscp(&aux);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

uint64_t ticks_overhead(void) {
    /* 取多轮最小值：偶发中断会把个别样本拉长，最小值最接近真实空转 */
    uint64_t best = UINT64_MAX;
    for (int i = 0; i < 20000; i++) {
        uint64_t t0 = ticks_now();
        uint64_t t1 = ticks_now();
        uint64_t d = t1 - t0;
        if (d < best) best = d;
    }
    return best == UINT64_MAX ? 0 : best;
}

uint64_t tsc_frequency_hz(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    uint64_t c0 = ticks_now();
    struct timespec sleep = { 0, 50 * 1000 * 1000 }; /* 50 ms */
    nanosleep(&sleep, NULL);
    uint64_t c1 = ticks_now();
    clock_gettime(CLOCK_MONOTONIC, &b);

    uint64_t wall_ns = (uint64_t)(b.tv_sec - a.tv_sec) * 1000000000ull
                     + (uint64_t)(b.tv_nsec - a.tv_nsec);
    if (wall_ns == 0) return 0;
#if TICKS_HAVE_TSC
    return (c1 - c0) * 1000000000ull / wall_ns;
#else
    /* 非 TSC 平台，计数单位就是纳秒 */
    return 1000000000ull;
#endif
}
