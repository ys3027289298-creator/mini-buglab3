#ifndef REALLOCPTR_H
#define REALLOCPTR_H

#include <stddef.h>

/*
 * 动态数组：追加元素，满了扩容（容量从 4 起步，每次翻倍）。
 *
 * 指针纪律（本次重做的核心约定）：
 *   1. 扩容只能通过 realloc 的返回值拿到新地址，先存到临时变量，
 *      成功之后才提交到 x->v；任何缓存的旧地址在搬家后一律失效。
 *   2. 读元素统一走 vec_get()，它每次都从 x->v 现取地址，
 *      不允许在外层长期保存 int* 后跨扩容使用。
 *   3. 扩容失败时 x->v 保持指向旧缓冲，已写入的数据一个不丢。
 */
typedef struct {
    int *v;
    size_t n;
    size_t cap;
    size_t grows; /* 历史扩容（搬家）次数 */
} vec_t;

void   vec_init(vec_t *x);
/* 追加成功返回 1；扩容失败返回 0，且数组状态（含旧数据）保持不变 */
int    vec_push(vec_t *x, int val);
/* 唯一合法的读入口：每次都重新取 x->v，下标越界返回 -1 并置 *ok=0 */
int    vec_get(const vec_t *x, size_t i, int *ok);
size_t vec_len(const vec_t *x);
size_t vec_cap(const vec_t *x);
size_t vec_grows(const vec_t *x);
void   vec_free(vec_t *x);

#endif
