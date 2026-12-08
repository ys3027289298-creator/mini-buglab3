#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "sigring.h"

/* 环形缓冲单测：容量取整、满则丢弃、提交后可消费、消费后槽位复用 */

#define BASE_HZ 1000000000ull /* 1GHz 时 1 周期 == 1ns，便于断言 */

int main(void) {
    setbuf(stdout, NULL);
    const uint32_t cap_req = 4;
    sig_slot_t *slots = calloc(cap_req, sizeof *slots);
    sigring_t r;
    sigring_init(&r, slots, cap_req, BASE_HZ);
    if (r.cap != 4) {
        printf("sigring: FAIL cap rounded to %u\n", r.cap);
        return 1;
    }

    /* 填满 4 个槽，第 5 次预留必须失败，且不能阻塞 */
    sig_slot_t *got[4];
    for (int i = 0; i < 4; i++) {
        got[i] = sigring_reserve(&r);
        if (!got[i]) { printf("sigring: FAIL early full at %d\n", i); return 1; }
        got[i]->ev.signo = 10 + i;
        got[i]->ev.tsc_enter = 100;
        got[i]->ev.tsc_leave = 140; /* 40 周期 */
    }
    if (sigring_reserve(&r)) {
        printf("sigring: FAIL reserve on full ring succeeded\n");
        return 1;
    }

    /* 模拟处理器的丢弃统计路径 */
    atomic_fetch_add_explicit(&r.dropped, 1, memory_order_relaxed);

    /* 未提交时 drain 必须返回 0 */
    sig_event_t out[8];
    if (sigring_drain(&r, out, 8) != 0) {
        printf("sigring: FAIL drained uncommitted slot\n");
        return 1;
    }

    /* 队头阻塞：只提交槽 1/2/3，槽 0 未就绪时 drain 必须停在队头 */
    sigring_commit(got[2]);
    sigring_commit(got[1]);
    sigring_commit(got[3]);
    if (sigring_drain(&r, out, 8) != 0) {
        printf("sigring: FAIL head-of-line not respected\n");
        return 1;
    }
    sigring_commit(got[0]);
    size_t n = sigring_drain(&r, out, 8);
    if (n != 4) { printf("sigring: FAIL drain n=%zu\n", n); return 1; }
    for (int i = 0; i < 4; i++) {
        if (out[i].signo != 10 + i) {
            printf("sigring: FAIL order at %d got %d\n", i, out[i].signo);
            return 1;
        }
        sigring_record_latency(&r, &out[i]);
    }

    /* 消费后槽位必须能复用，dropped 计数保持不丢 */
    sig_slot_t *again = sigring_reserve(&r);
    if (!again) { printf("sigring: FAIL slot not reused\n"); return 1; }
    again->ev.signo = 99;
    again->ev.tsc_enter = 0;
    again->ev.tsc_leave = 0;
    sigring_commit(again);
    n = sigring_drain(&r, out, 8);
    if (n != 1 || out[0].signo != 99) {
        printf("sigring: FAIL reuse drain\n");
        return 1;
    }

    /* 4 条 40ns 样本，p50 应落在包含 40ns 的桶区间（40~44ns 桶，上界 44） */
    uint32_t p50 = sigring_percentile_ns(&r, 500);
    if (p50 == 0 || p50 < 40 || p50 > 44) {
        printf("sigring: FAIL p50=%u ns\n", p50);
        return 1;
    }

    sigring_snapshot_t s;
    sigring_snapshot(&r, &s);
    if (s.dropped != 1 || s.consumed != 5) {
        printf("sigring: FAIL snapshot dropped=%llu consumed=%llu\n",
               (unsigned long long)s.dropped,
               (unsigned long long)s.consumed);
        return 1;
    }

    free(slots);
    printf("sigring: PASS cap/full/drop/order/reuse/percentile p50=%uns\n", p50);
    return 0;
}
