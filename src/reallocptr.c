#include "reallocptr.h"

#include <stdint.h>
#include <stdlib.h>

/*
 * 故障注入钩子：仅测试构建（-DVEC_FAULT_INJECTION）时存在。
 * 在第 N 次底层分配请求上让 vec_realloc 返回 NULL，模拟搬家失败。
 * 生产构建里 vec_realloc 直接展开为 realloc，热路径零额外开销。
 */
#ifdef VEC_FAULT_INJECTION
static size_t vec_alloc_calls;     /* 底层分配调用计数 */
static size_t vec_fault_at;        /* 第几次调用失败，0 表示永不失败 */
static int    vec_fault_armed;
void vec_fault_arm(size_t fail_on_call) {
    vec_fault_armed = 1;
    vec_fault_at = fail_on_call;
    /* 不重置调用计数：调用方按“下一次分配”的绝对序号布防 */
}
void vec_fault_reset(void) {
    vec_fault_armed = 0;
    vec_alloc_calls = 0;
}
void vec_fault_disarm(void) { vec_fault_armed = 0; }
size_t vec_alloc_call_count(void) { return vec_alloc_calls; }

static void *vec_realloc(void *p, size_t bytes) {
    size_t call_no = ++vec_alloc_calls;
    if (vec_fault_armed && call_no == vec_fault_at)
        return NULL;                 /* 模拟在搬家那一刻分配失败 */
    return realloc(p, bytes);
}
#else
#define vec_realloc(p, bytes) realloc((p), (bytes))
#endif

/*
 * 缓存失效通知钩子：每次成功搬家后触发，测试用它验证三处缓存点
 * 是否都重新取了地址。生产构建为空，零开销。
 */
#ifdef VEC_CACHE_TRACE
/* 弱定义：测试程序不覆盖时也能链接，覆盖时以测试版为准。
 * 旧地址以 uintptr_t 传递——只作地址数值比对，绝不解引用。 */
__attribute__((weak))
void vec_cache_invalidate_hook(uintptr_t old_addr, const void *new_p,
                               size_t n_moved) {
    (void)old_addr; (void)new_p; (void)n_moved;
}
#define VEC_INVALIDATE(old_addr, new_p, n) \
    vec_cache_invalidate_hook((old_addr), (new_p), (n))
#else
#define VEC_INVALIDATE(old_addr, new_p, n) ((void)0)
#endif

void vec_init(vec_t *x) {
    x->v = NULL;
    x->n = x->cap = 0;
    x->grows = 0;
}

int vec_push(vec_t *x, int val) {
    if (x->n == x->cap) {
        /* 增长策略保持不变：首容 4，之后每次翻倍 */
        size_t nc = x->cap ? x->cap * 2 : 4;

        /*
         * 失败路径先保住旧指针：realloc 的结果只进临时变量 nv，
         * 在确认成功之前绝不碰 x->v。realloc 失败时返回 NULL 且
         * 原缓冲仍然有效，x->v 原样保留，旧数据一个不丢。
         */
#ifdef VEC_CACHE_TRACE
        /* old_addr 只保存“地址数值”，搬家后仅用于缓存失效比对，
         * 任何路径都不会经它解引用；非跟踪构建里不存在这个变量，
         * 热路径保持零额外开销。 */
        uintptr_t old_addr = (uintptr_t)x->v;
#endif
        int *nv = vec_realloc(x->v, nc * sizeof(int));
        if (!nv)
            return 0;

        /* 成功提交：此后只认新指针 nv（即新的 x->v）。 */
        x->v = nv;
        x->cap = nc;
        x->grows++;
        VEC_INVALIDATE(old_addr, nv, x->n);
        /* 旧地址到此为止，后面任何访问都必须从 x->v 重新取。 */
    }
    x->v[x->n++] = val;
    return 1;
}

int vec_get(const vec_t *x, size_t i, int *ok) {
    if (i >= x->n) {                 /* 越界不当作合法读出 */
        if (ok) *ok = 0;
        return 0;
    }
    /* 每次读都从结构体现取基址，绝不使用调用方缓存的旧地址 */
    if (ok) *ok = 1;
    return x->v[i];
}

size_t vec_len(const vec_t *x)   { return x->n; }
size_t vec_cap(const vec_t *x)   { return x->cap; }
size_t vec_grows(const vec_t *x) { return x->grows; }

void vec_free(vec_t *x) {
    free(x->v);
    x->v = NULL;
    x->n = x->cap = x->grows = 0;
}
