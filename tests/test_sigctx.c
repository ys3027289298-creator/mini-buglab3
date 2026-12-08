#include <pthread.h>
#include <stdio.h>
#include "sigctx.h"

static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 50000; i++) raise_signal();
    return NULL;
}

int main(void) {
    setbuf(stdout, NULL);
    install_counter();
    pthread_t a, b, c, d;
    pthread_create(&a, NULL, worker, NULL);
    pthread_create(&b, NULL, worker, NULL);
    pthread_create(&c, NULL, worker, NULL);
    pthread_create(&d, NULL, worker, NULL);
    pthread_join(a, NULL); pthread_join(b, NULL);
    pthread_join(c, NULL); pthread_join(d, NULL);
    printf("sigctx: count=%d\n", signal_count());
    return 0;
}
