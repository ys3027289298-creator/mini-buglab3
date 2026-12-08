#include "lockleak.h"

#include <pthread.h>
#include <stdlib.h>

/*
 * 锁的生命周期由作用域对象管理：进入作用域时加锁，离开作用域时由
 * cleanup 自动解锁。所有 return（包括出错分支）都会触发释放，
 * 新增分支不需要再记得手工 unlock。
 *
 * 代价是每次调用多一次栈对象的构造/析构，在 40us/笔 的预算内可接受。
 */
typedef struct {
    pthread_mutex_t *mu;
    int held;
} acct_guard_t;

static void acct_guard_release(acct_guard_t *g) {
    if (g->held) {
        g->held = 0;
        pthread_mutex_unlock(g->mu);
    }
}

static int acct_guard_acquire(acct_guard_t *g, pthread_mutex_t *mu) {
    g->mu = mu;
    g->held = 0;
    if (mu == NULL) {
        return -1;
    }
    int rc = pthread_mutex_lock(mu);
    if (rc == 0) {
        g->held = 1;
    }
    return rc;
}

/* 声明一个离开作用域即自动解锁的守卫，必须在函数体开头使用。 */
#define ACCT_GUARD(name) \
    acct_guard_t name __attribute__((cleanup(acct_guard_release)))

void acct_init(acct_t *a) {
    a->mu = calloc(1, sizeof(pthread_mutex_t));
    if (a->mu != NULL) {
        pthread_mutex_init(a->mu, 0);
    }
    a->balance = 0;
    a->errors = 0;
}

void acct_destroy(acct_t *a) {
    if (a->mu != NULL) {
        pthread_mutex_destroy(a->mu);
        free(a->mu);
        a->mu = NULL;
    }
    a->balance = 0;
    a->errors = 0;
}

int acct_add(acct_t *a, long amount) {
    ACCT_GUARD(guard);
    if (acct_guard_acquire(&guard, a->mu) != 0) {
        return 0;
    }

    if (amount < 0) {
        /* 出错分支：没有手工解锁，守卫在作用域结束时释放锁。 */
        a->errors++;
        return 0;
    }
    if (a->balance + amount < 0) {
        a->errors++;
        return 0;
    }
    a->balance += amount;
    return 1;
}

long acct_balance(acct_t *a) {
    ACCT_GUARD(guard);
    if (acct_guard_acquire(&guard, a->mu) != 0) {
        return 0;
    }
    long v = a->balance;
    return v;
}

int acct_errors(acct_t *a) {
    ACCT_GUARD(guard);
    if (acct_guard_acquire(&guard, a->mu) != 0) {
        return 0;
    }
    return a->errors;
}
