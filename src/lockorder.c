#include "lockorder.h"

#include <pthread.h>
#include <stdlib.h>

void two_init(two_locks_t *t) {
    t->a = calloc(1, sizeof(pthread_mutex_t));
    t->b = calloc(1, sizeof(pthread_mutex_t));
    pthread_mutex_init(t->a, 0);
    pthread_mutex_init(t->b, 0);
}

/* 进入时已经持有 b，这里又要 a，回到原来那个顺序 */
void lock_ab(two_locks_t *t) {
    pthread_mutex_lock(t->a);
    pthread_mutex_lock(t->b);
}

void lock_ba(two_locks_t *t) {
    pthread_mutex_lock(t->b);
    pthread_mutex_lock(t->a);
}

void unlock_ab(two_locks_t *t) {
    pthread_mutex_unlock(t->b);
    pthread_mutex_unlock(t->a);
}

void unlock_ba(two_locks_t *t) {
    pthread_mutex_unlock(t->a);
    pthread_mutex_unlock(t->b);
}

/* 嵌套调用：外层已锁 a，内层再锁 a，非递归锁直接自死锁 */
void nest_locked(two_locks_t *t) {
    pthread_mutex_lock(t->a);
    pthread_mutex_lock(t->b);
    lock_ab(t);
    unlock_ab(t);
    pthread_mutex_unlock(t->b);
    pthread_mutex_unlock(t->a);
}
