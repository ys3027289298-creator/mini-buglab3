#include "flexarr.h"

#include <stdlib.h>

#define MSG_MAGIC 0x4D534731u /* "MSG1"，头完整性标记 */

/* 头完好性：magic 未被动过，且 n 落在合法区间内 */
static int msg_ok(const msg_t *m) {
    return m && m->magic == MSG_MAGIC && m->n >= 1 && m->n <= MSG_MAX_N;
}

msg_t *msg_new(unsigned n) {
    if (n < 1 || n > MSG_MAX_N) return 0;
    /* 头与数组一次分完：sizeof *m 只含头（柔性数组不占字节），
     * 后面紧跟 n 个元素。n <= 300，这里不会溢出。 */
    msg_t *m = malloc(sizeof *m + (size_t)n * sizeof m->body[0]);
    if (!m) return 0;
    m->magic = MSG_MAGIC;
    m->n = n;
    return m;
}

void msg_free(msg_t *m) {
    free(m); /* 单块分配，一次 free 即可 */
}

unsigned msg_len(const msg_t *m) {
    return msg_ok(m) ? m->n : 0;
}

int msg_set(msg_t *m, unsigned i, int v) {
    if (!msg_ok(m) || i >= m->n) return -1;
    m->body[i] = v;
    return 0;
}

int msg_get(const msg_t *m, unsigned i, int *out) {
    if (!msg_ok(m) || i >= m->n || !out) return -1;
    *out = m->body[i];
    return 0;
}

int msg_sum(const msg_t *m, unsigned n, long *out) {
    /* 遍历边界以分配时的个数为准：调用方传回的 n 必须和头里
     * 存的一致。头被写坏（magic/n 变了）时拒绝遍历，而不是
     * 顺着坏掉的边界读出界。 */
    if (!msg_ok(m) || n != m->n || !out) return -1;
    long s = 0;
    for (unsigned i = 0; i < n; i++) s += m->body[i];
    *out = s;
    return 0;
}
