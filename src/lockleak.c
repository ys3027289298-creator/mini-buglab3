#include "lockleak.h"

#include <pthread.h>
#include <stdlib.h>

void acct_init(acct_t *a) {
    a->mu = calloc(1, sizeof(pthread_mutex_t));
    pthread_mutex_init(a->mu, 0);
    a->balance = 0;
    a->errors = 0;
}

int acct_add(acct_t *a, long amount) {
    pthread_mutex_lock(a->mu);
    if (amount < 0) {
        /* 出错分支直接返回，锁没有释放 */
        a->errors++;
        return 0;
    }
    if (a->balance + amount < 0) {
        a->errors++;
        return 0;          /* 这里同样没解锁 */
    }
    a->balance += amount;
    pthread_mutex_unlock(a->mu);
    return 1;
}

long acct_balance(acct_t *a) {
    pthread_mutex_lock(a->mu);
    long v = a->balance;
    pthread_mutex_unlock(a->mu);
    return v;
}

int acct_errors(acct_t *a) {
    return a->errors;
}
