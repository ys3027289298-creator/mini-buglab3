#include <pthread.h>
#include <stdio.h>
#include "threadglobal.h"

static void *worker(void *arg) {
    int *v = arg;
    for (int r = 0; r < 200; r++) tag_all(v, 4);
    return NULL;
}

int main(void) {
    setbuf(stdout, NULL);
    int a[4] = {1, 2, 3, 4};
    int b[4] = {7, 8, 9, 10};
    pthread_t x, y;
    pthread_create(&x, NULL, worker, a);
    pthread_create(&y, NULL, worker, b);
    pthread_join(x, NULL);
    pthread_join(y, NULL);
    int t = last_tag();
    printf("threadglobal: last=%d valid=%d\n", t, (t >= 1 && t <= 4) || (t >= 7 && t <= 10));
    return 0;
}
