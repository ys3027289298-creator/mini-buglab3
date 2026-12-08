#ifndef FLEXARR_H
#define FLEXARR_H

/*
 * 消息体内存布局（头与数组一起分配，单块，不拆开）：
 *
 *   +-----------+------+------------------+
 *   | magic (4) | n(4) | body[0..n-1]     |
 *   +-----------+------+------------------+
 *   |<-- sizeof(msg_t)->|<- n*sizeof(int)->|
 *
 * 一条消息 = msg_new 的一次分配：头部 sizeof(msg_t) 字节
 * （magic + 元素个数 n），后面紧跟 n 个 int 的柔性数组。
 * 分界只有一条：sizeof(msg_t)。分配大小只由 msg_new 计算，
 * 调用方不需要、也不允许自己再“加上头”。
 *
 * 遍历规则：上层保存 msg_new 时用的元素个数，遍历（msg_sum）
 * 时原样传回；接口会拿它和头里的 n 交叉比对，头被写坏
 * （magic 或 n 变了）时拒绝遍历，而不是跟着坏掉的边界走。
 */

#define MSG_MAX_N 300u /* 元素个数合法区间：[1, 300] */

typedef struct {
    unsigned magic; /* 头完整性标记，见 src/flexarr.c */
    unsigned n;     /* 分配时的元素个数 */
    int body[];     /* 柔性数组，与头同一块内存 */
} msg_t;

/* 按 n 个元素分配一条消息（含头部）。n 不在 [1, MSG_MAX_N] 时返回 NULL */
msg_t *msg_new(unsigned n);
/* 释放整条消息（头与数组同块，一次 free） */
void msg_free(msg_t *m);
/* 头完好返回元素个数，头损坏返回 0 */
unsigned msg_len(const msg_t *m);
/* 写第 i 个元素；0 成功，-1 表示头损坏或 i 越界 */
int msg_set(msg_t *m, unsigned i, int v);
/* 读第 i 个元素；0 成功，-1 表示头损坏或 i 越界 */
int msg_get(const msg_t *m, unsigned i, int *out);
/*
 * 对前 n 个元素求和，n 必须是分配时传给 msg_new 的个数。
 * 0 成功；-1 表示头损坏或 n 与分配个数不一致（此时不遍历）。
 */
int msg_sum(const msg_t *m, unsigned n, long *out);

#endif
