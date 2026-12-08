#include <stddef.h>
/* 两把锁的容器 */
typedef struct {
    void *a;
    void *b;
} two_locks_t;

void two_init(two_locks_t *t);
/* 先 a 后 b */
void lock_ab(two_locks_t *t);
/* 先 b 后 a */
void lock_ba(two_locks_t *t);
void unlock_ab(two_locks_t *t);
void unlock_ba(two_locks_t *t);
void nest_locked(two_locks_t *t);
