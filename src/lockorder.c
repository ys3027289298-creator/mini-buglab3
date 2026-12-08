#include "lockorder.h"

#include <assert.h>
#include <pthread.h>

static void mu_init(pthread_mutex_t *mu) {
    pthread_mutexattr_t attr;
    assert(pthread_mutexattr_init(&attr) == 0);
    /* 显式普通非递归锁：重入即死锁，逼迫调用方把层次拆干净，
     * 而不是靠 PTHREAD_MUTEX_RECURSIVE 把重入掩盖过去。 */
    assert(pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_NORMAL) == 0);
    assert(pthread_mutex_init(mu, &attr) == 0);
    assert(pthread_mutexattr_destroy(&attr) == 0);
}

void two_init(two_locks_t *t) {
    t->work_count = 0;
    mu_init(&t->a);
    mu_init(&t->b);
}

void two_destroy(two_locks_t *t) {
    assert(pthread_mutex_destroy(&t->b) == 0);
    assert(pthread_mutex_destroy(&t->a) == 0);
}

void lock_ab(two_locks_t *t) {
    /* 固定层级顺序：先 A（层级 1）后 B（层级 2）。 */
    assert(pthread_mutex_lock(&t->a) == 0);
    assert(pthread_mutex_lock(&t->b) == 0);
}

void lock_a_only(two_locks_t *t) {
    assert(pthread_mutex_lock(&t->a) == 0);
}

void lock_b_only(two_locks_t *t) {
    assert(pthread_mutex_lock(&t->b) == 0);
}

void unlock_ab(two_locks_t *t) {
    /* 逆序释放，避免不必要的持有重叠。 */
    assert(pthread_mutex_unlock(&t->b) == 0);
    assert(pthread_mutex_unlock(&t->a) == 0);
}

void unlock_a(two_locks_t *t) {
    assert(pthread_mutex_unlock(&t->a) == 0);
}

void unlock_b(two_locks_t *t) {
    assert(pthread_mutex_unlock(&t->b) == 0);
}

void lock_ba(two_locks_t *t) {
    /* 反序对照：B -> A。生产变更路径不得调用（会与 lock_ab 的 A->B 成环）。 */
    assert(pthread_mutex_lock(&t->b) == 0);
    assert(pthread_mutex_lock(&t->a) == 0);
}

void unlock_ba(two_locks_t *t) {
    assert(pthread_mutex_unlock(&t->a) == 0);
    assert(pthread_mutex_unlock(&t->b) == 0);
}

void nest_step_ab_held(two_locks_t *t) {
    /* 内层执行体：前提是调用者已持有 a 和 b（见头文件契约）。
     * 这里只做受保护的工作，绝不调用任何 lock/unlock。 */
    t->work_count++;
}

void nest_step_a_held(two_locks_t *t) {
    /* 单 A 内层执行体：前提是调用者已持有 a；不触碰、也不假设 b。 */
    t->work_count++;
}

void nest_locked(two_locks_t *t) {
    /* 外层唯一加锁点；内层走 _held 无锁核心。 */
    lock_ab(t);
    nest_step_ab_held(t);
    unlock_ab(t);
}

long two_work_count(const two_locks_t *t) {
    return t->work_count;
}
