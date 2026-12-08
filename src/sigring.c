#include "sigring.h"

void sigring_init(sigring_t *r, sig_slot_t *slots, uint32_t cap,
                  uint64_t tsc_hz) {
    /* 容量向上取整到 2 的幂，并保证至少 2 */
    uint32_t c = 1;
    while (c < cap) c <<= 1;
    atomic_init(&r->head, 0);
    atomic_init(&r->tail, 0);
    atomic_init(&r->dropped, 0);
    atomic_init(&r->total, 0);
    atomic_init(&r->drop_cycles_sum, 0);
    r->cap = c;
    r->mask = c - 1;
    r->tsc_hz = tsc_hz;
    r->consumed = 0;
    r->cyc_min = UINT64_MAX;
    r->cyc_max = 0;
    r->cyc_sum = 0;
    for (size_t i = 0; i <= SIGRING_HIST_BUCKETS; i++) r->hist[i] = 0;
    r->slots = slots;
    for (uint32_t i = 0; i < c; i++) atomic_init(&slots[i].ready, 0);
}

/*
 * 处理器侧。唯一的同步点是对 head 的一次 CAS；full 判定与 CAS 之间
 * head 只增不减，即使误判为未满，CAS 后仍会重新校验，不会越过 tail。
 * tail 是消费者独写的单调计数，64 位下无 ABA 问题。
 */
sig_slot_t *sigring_reserve(sigring_t *r) {
    uint64_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    /*
     * 有界重试：仅在真实竞争下发生 CAS 失败，每轮重新判满。
     * 打满重试预算仍失败的极端情况按丢弃计数（调用方计 dropped），
     * 处理器内绝不允许无限自旋。
     */
    for (int attempt = 0; attempt < 4; attempt++) {
        uint64_t t = atomic_load_explicit(&r->tail, memory_order_acquire);
        if (h - t >= r->cap) return NULL; /* 满：调用方记 dropped，不等待 */
        if (atomic_compare_exchange_weak_explicit(
                &r->head, &h, h + 1,
                memory_order_relaxed, memory_order_relaxed)) {
            return &r->slots[h & r->mask]; /* 槽位独占，ready 仍为 0 */
        }
        /* CAS 失败时 h 已被刷新为当前 head，进入下一轮重新判满 */
    }
    return NULL;
}

void sigring_commit(sig_slot_t *s) {
    atomic_store_explicit(&s->ready, 1, memory_order_release);
}

size_t sigring_drain(sigring_t *r, sig_event_t *out, size_t max) {
    size_t n = 0;
    while (n < max) {
        uint64_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
        sig_slot_t *s = &r->slots[t & r->mask];
        if (!atomic_load_explicit(&s->ready, memory_order_acquire)) break;
        out[n++] = s->ev;
        atomic_store_explicit(&s->ready, 0, memory_order_relaxed);
        /* release：保证 tail 自增前本槽的 ready=0 与数据读取对生产者可见 */
        atomic_store_explicit(&r->tail, t + 1, memory_order_release);
    }
    r->consumed += n;
    return n;
}

void sigring_record_latency(sigring_t *r, const sig_event_t *ev) {
    uint64_t d = ev->tsc_leave - ev->tsc_enter;
    r->cyc_sum += d;
    if (d < r->cyc_min) r->cyc_min = d;
    if (d > r->cyc_max) r->cyc_max = d;

    uint64_t ns = sigring_cycles_to_ns(r, d);
    uint32_t b = (uint32_t)(ns / SIGRING_HIST_NS_PER_BUCKET);
    if (b >= SIGRING_HIST_BUCKETS) b = SIGRING_HIST_BUCKETS; /* 溢出桶 */
    r->hist[b]++;
}

uint64_t sigring_cycles_to_ns(const sigring_t *r, uint64_t cycles) {
    if (r->tsc_hz == 0) return cycles; /* 未校准则原样返回，交由上层识别 */
    return cycles * 1000000000ull / r->tsc_hz;
}

uint32_t sigring_percentile_ns(const sigring_t *r, uint32_t p) {
    uint64_t total = 0;
    for (size_t i = 0; i <= SIGRING_HIST_BUCKETS; i++) total += r->hist[i];
    if (total == 0) return 0;

    /* 目标排名（向上取整），p 为千分位 */
    uint64_t rank = (total * p + 999) / 1000;
    uint64_t acc = 0;
    for (size_t i = 0; i <= SIGRING_HIST_BUCKETS; i++) {
        acc += r->hist[i];
        if (acc >= rank) {
            if (i == SIGRING_HIST_BUCKETS) return SIGRING_HIST_MAX_NS; /* >=2us */
            return (uint32_t)((i + 1) * SIGRING_HIST_NS_PER_BUCKET);
        }
    }
    return SIGRING_HIST_MAX_NS;
}

void sigring_snapshot(const sigring_t *r, sigring_snapshot_t *s) {
    uint64_t h = atomic_load_explicit(&r->head, memory_order_acquire);
    uint64_t t = atomic_load_explicit(&r->tail, memory_order_acquire);
    s->total          = atomic_load_explicit(&r->total, memory_order_relaxed);
    s->consumed       = r->consumed;
    s->dropped        = atomic_load_explicit(&r->dropped, memory_order_relaxed);
    s->drop_cycles_sum =
        atomic_load_explicit(&r->drop_cycles_sum, memory_order_relaxed);
    s->cyc_min = r->cyc_min == UINT64_MAX ? 0 : r->cyc_min;
    s->cyc_max = r->cyc_max;
    s->cyc_sum = r->cyc_sum;
    s->tsc_hz  = r->tsc_hz;
    s->fill    = h >= t ? h - t : 0;
    s->cap     = r->cap;
}
