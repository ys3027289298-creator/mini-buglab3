#include "sigctx.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SIGCTX_DEFAULT_CAP 4096u

static sigring_t  g_ring;
static sig_slot_t *g_slots;
static int        g_inited;

uint64_t tsc_read(void) {
    uint32_t lo, hi;
    /* "memory" 屏障阻止编译器把处理器内的访存重排到 rdtsc 两侧 */
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return ((uint64_t)hi << 32) | lo;
}

uint64_t tsc_calibrate(void) {
    struct timespec t0, t1;
    struct timespec dur = {0, 50 * 1000 * 1000}; /* 50ms */
    uint64_t c0 = tsc_read();
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (nanosleep(&dur, &dur) != 0) {
        /* 被信号打断则按剩余时间继续 */
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    uint64_t c1 = tsc_read();
    uint64_t ns = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull
                + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
    if (ns == 0) return 0;
    return (c1 - c0) * 1000000000ull / ns;
}

void sigctx_init(uint32_t cap) {
    if (g_inited) return;
    uint64_t hz = tsc_calibrate();

    /* 分配只发生在启动期普通上下文，处理器内永远不分配 */
    uint32_t c = 1;
    while (c < cap) c <<= 1;
    g_slots = calloc(c, sizeof *g_slots);
    if (!g_slots) abort();
    sigring_init(&g_ring, g_slots, c, hz);
    g_inited = 1;
}

/*
 * 信号处理器本体。允许出现的东西被刻意压到最少：
 *   tsc_read            —— 一条 rdtsc 指令
 *   原子自增 total      —— 一次 lock xadd
 *   sigring_reserve     —— 一次 CAS（无锁）
 *   sigring_commit      —— 一次 release 存储
 * 缓冲满只做两个 relaxed 原子加（dropped / drop_cycles_sum）后立即返回。
 * 禁止出现：snprintf/strlen 等格式化、malloc/free、互斥锁、errno 依赖。
 */
static void on_signal(int sig, siginfo_t *info, void *ucontext) {
    (void)ucontext;
    uint64_t t0 = tsc_read();
    sigring_t *r = &g_ring;

    /* 唯一的一次自增：处理器被调用的总次数 */
    atomic_fetch_add_explicit(&r->total, 1, memory_order_relaxed);

    sig_slot_t *s = sigring_reserve(r);
    if (s == NULL) {
        /* 缓冲满：计数后立刻返回，不阻塞、不自旋、不静默丢 */
        uint64_t t1 = tsc_read();
        atomic_fetch_add_explicit(&r->dropped, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&r->drop_cycles_sum, t1 - t0,
                                  memory_order_relaxed);
        return;
    }

    s->ev.signo      = sig;
    s->ev.code       = info ? info->si_code : 0;
    s->ev.sender_pid = info ? info->si_pid : 0;
    s->ev.sender_uid = info ? info->si_uid : 0;
    s->ev.fault_addr = info ? info->si_addr : 0;
    s->ev.tsc_enter  = t0;
    s->ev.tsc_leave  = tsc_read();
    sigring_commit(s);
}

void install_counter(void) {
    if (!g_inited) sigctx_init(SIGCTX_DEFAULT_CAP);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sigemptyset(&sa.sa_mask); /* 不屏蔽同类信号，嵌套由无锁结构保证安全 */
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGUSR1, &sa, 0);
    sigaction(SIGUSR2, &sa, 0);
}

int signal_count(void) {
    return (int)atomic_load_explicit(&g_ring.total, memory_order_relaxed);
}

void raise_signal(void) {
    raise(SIGUSR1);
}

sigring_t *sigctx_ring(void) {
    return &g_ring;
}
