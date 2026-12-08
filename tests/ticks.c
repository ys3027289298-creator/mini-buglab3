#include "ticks.h"

#include <time.h>
#include <x86intrin.h>

uint64_t ticks_now(void) {
    unsigned int aux;
    return __rdtscp(&aux);
}

uint64_t ticks_overhead(void) {
    enum { N = 1024 };
    uint64_t best = UINT64_MAX;
    for (int i = 0; i < N; i++) {
        uint64_t t0 = ticks_now();
        uint64_t t1 = ticks_now();
        uint64_t d = t1 - t0;
        if (d < best) best = d;
    }
    return best;
}

uint64_t tsc_frequency_hz(void) {
    struct timespec ts0, ts1;
    uint64_t c0 = ticks_now();
    clock_gettime(CLOCK_MONOTONIC, &ts0);

    struct timespec sleep = { 0, 50 * 1000 * 1000 }; /* 50 ms */
    nanosleep(&sleep, NULL);

    uint64_t c1 = ticks_now();
    clock_gettime(CLOCK_MONOTONIC, &ts1);

    uint64_t wall_ns = (uint64_t)(ts1.tv_sec - ts0.tv_sec) * 1000000000ULL
                     + (uint64_t)(ts1.tv_nsec - ts0.tv_nsec);
    uint64_t cycles = c1 - c0;
    if (wall_ns == 0) return 0;
    return cycles * 1000000000ULL / wall_ns;
}
