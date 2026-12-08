#include <stddef.h>

typedef struct {
    unsigned n;
    int body[];
} msg_t;

/* 按 n 个元素分配一条消息 */
msg_t *msg_new(unsigned n);
/* 填入第 i 个元素 */
void msg_set(msg_t *m, unsigned i, int v);
/* 求和 */
long msg_sum(const msg_t *m);
