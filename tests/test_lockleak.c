#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>
#include "lockleak.h"

static acct_t g;

static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 1000; i++) {
        acct_add(&g, 10);
        acct_add(&g, -1);   /* 一次出错路径就够了，后面全被锁住 */
    }
    return NULL;
}

int main(void) {
    setbuf(stdout, NULL);
    acct_init(&g);
    pthread_t a;
    pthread_create(&a, NULL, worker, NULL);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 2;
    int r = pthread_timedjoin_np(a, NULL, &ts);
    if (r == ETIMEDOUT) {
        printf("lockleak: worker stuck, errors=%d balance=%ld\n",
               acct_errors(&g), g.balance);
    } else {
        printf("lockleak: finished errors=%d balance=%ld\n",
               acct_errors(&g), g.balance);
    }
    return 0;
}
