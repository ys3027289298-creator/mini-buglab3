#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include "sigctx.h"
#include "sigring.h"

static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 50000; i++) raise_signal();
    return NULL;
}

int main(void) {
    setbuf(stdout, NULL);
    sigctx_init(1024); /* 小容量，制造满缓冲压力 */
    install_counter();

    pthread_t a, b, c, d;
    pthread_create(&a, NULL, worker, NULL);
    pthread_create(&b, NULL, worker, NULL);
    pthread_create(&c, NULL, worker, NULL);
    pthread_create(&d, NULL, worker, NULL);
    pthread_join(a, NULL); pthread_join(b, NULL);
    pthread_join(c, NULL); pthread_join(d, NULL);

    /* join 之后所有已预留槽位都已提交，drain 到空即可 */
    sigring_t *r = sigctx_ring();
    sig_event_t batch[256];
    uint64_t consumed = 0;
    size_t n;
    while ((n = sigring_drain(r, batch, 256)) > 0) {
        for (size_t i = 0; i < n; i++) {
            if (batch[i].signo != SIGUSR1) {
                printf("sigctx: FAIL unexpected signo %d\n", batch[i].signo);
                return 1;
            }
            if (batch[i].tsc_leave < batch[i].tsc_enter) {
                printf("sigctx: FAIL tsc ordering\n");
                return 1;
            }
        }
        consumed += n;
    }

    sigring_snapshot_t s;
    sigring_snapshot(r, &s);
    uint64_t total = s.total, dropped = s.dropped;
    printf("sigctx: total=%llu consumed=%llu dropped=%llu\n",
           (unsigned long long)total, (unsigned long long)consumed,
           (unsigned long long)dropped);
    printf("sigctx: signal_count()=%d\n", signal_count());

    if (total != consumed + dropped) {
        printf("sigctx: FAIL invariant total != consumed + dropped\n");
        return 1;
    }
    if (total != (uint64_t)signal_count()) {
        printf("sigctx: FAIL signal_count mismatch\n");
        return 1;
    }
    printf("sigctx: PASS invariant total == consumed + dropped\n");
    return 0;
}
