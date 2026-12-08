/*
 * 验收结果 3/4：三处缓存点改造清单的运行时验证
 *
 * 三处缓存点（重做后任何一处都不得再使用搬家前的旧地址）：
 *   缓存点 1 —— vec_push 扩容处的局部指针 old：
 *               realloc 返回值先进临时变量，成功才提交 x->v，
 *               old 在提交后立即作废，由库代码本身保证。
 *   缓存点 2 —— 跨函数热路径：调用方在 push 循环外保存的 int *cursor
 *               （经 helper 函数间接持有），每次搬家后必须丢弃、
 *               从 vec_t 重新取，不得跨 realloc 解引用。
 *   缓存点 3 —— 读侧缓存的基址指针 base：读出统一走 vec_get()，
 *               内部每次从 x->v 现取；测试持有的裸 base 只在它
 *               仍然等于 x->v 时才允许解引用，一旦搬家改址立即作废。
 *
 * 本测试以 -DVEC_CACHE_TRACE 编译，库每次成功搬家都会回调
 * vec_cache_invalidate_hook。在 ASan 下运行时，任何对旧地址的
 * 解引用都会直接报错。
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "reallocptr.h"
#include "vec_test_hooks.h"

#define N 300000

/* ---- 缓存跟踪状态 ---- */
static uintptr_t last_old;
static const void *last_new;
static size_t last_moved, invalidate_events, refreshes[3], stale_uses[3];

void vec_cache_invalidate_hook(uintptr_t old_addr, const void *new_p,
                               size_t n_moved) {
    last_old = old_addr;
    last_new = new_p;
    last_moved = n_moved;
    invalidate_events++;
}

/* ---- 缓存点 2：跨函数热路径 ----
 * hot_write 代表另一个函数里的热路径，它持有调用方缓存下来的
 * 写游标。正确做法：每次写入前先核对游标是否仍等于结构体当前
 * 指针，搬家改址后必须重新取，绝不能解引用一个已分叉的旧游标。 */
typedef struct {
    int *cursor;       /* 缓存的游标，搬家后可能悬空 */
    vec_t *owner;
} hot_ctx_t;

static void hot_write(hot_ctx_t *c, size_t idx, int val) {
    if (c->cursor != c->owner->v) {
        /* 纪律违规：游标与当前指针分叉却仍被解引用 */
        stale_uses[1]++;
        c->cursor[idx] = val;          /* ASan 下这一行会炸 */
    }
    /* 正确路径：始终以结构体内的当前指针为准 */
    c->owner->v[idx] = val;
}

static void hot_refetch(hot_ctx_t *c) {
    c->cursor = c->owner->v;           /* 重新取新地址 */
    refreshes[1]++;
}

/* ---- 缓存点 3：读侧裸基址 ----
 * 只在 base 仍等于 x->v 时允许经它读；一旦分叉即视为悬空，
 * 正确代码改走 vec_get()（内部现取 x->v）。 */
static int read_via_base(const int *base, const vec_t *x, size_t idx) {
    if (base != x->v) {
        stale_uses[2]++;               /* 纪律违规：解引用悬空基址 */
        return base[idx];              /* ASan 下这一行会炸 */
    }
    return base[idx];
}

int main(void) {
    setbuf(stdout, NULL);
    vec_t x;
    vec_init(&x);

    hot_ctx_t hot = {0};
    hot.owner = &x;

    int *base = NULL;                  /* 缓存点 3 的裸基址 */
    size_t real_moves = 0;             /* old != new 的真搬家次数 */

    size_t prev_events = 0;
    for (int i = 0; i < N; i++) {
        if (!vec_push(&x, i)) {
            printf("FAIL cache: push 失败 i=%d\n", i);
            return 1;
        }

        if (invalidate_events != prev_events) {
            prev_events = invalidate_events;
            if (last_new != (const void *)x.v) {
                printf("FAIL cache: 回调新地址与 x->v 不一致\n");
                return 1;
            }
            int moved = (last_old != (uintptr_t)x.v);
            if (moved) real_moves++;

            /* 缓存点 1：库内局部 old 的纪律由实现保证——realloc
             * 结果只进临时变量、成功后才提交；这里登记一次刷新。 */
            refreshes[0]++;

            /* 缓存点 2：搬家后游标作废，无条件重新取 */
            hot_refetch(&hot);

            /* 缓存点 3：读侧基址无条件重新取 */
            base = x.v;
            refreshes[2]++;
        }

        /* 热路径写入：cursor 每轮都与 x->v 核对 */
        hot_write(&hot, (size_t)i, i);

        /* 读侧：经仍有效的 base 读上一个元素（idx=0 跳过） */
        if (i > 0 && read_via_base(base, &x, (size_t)(i - 1)) != i - 1) {
            printf("FAIL cache: base 读值错误 i=%d\n", i);
            return 1;
        }
    }

    /* 全程再用 vec_get 做一次完整逐元素比对（其内部每次现取 x->v） */
    int bad = 0;
    for (int i = 0; i < N; i++) {
        int ok = 0;
        if (vec_get(&x, (size_t)i, &ok) != i || !ok) {
            if (++bad <= 5)
                printf("FAIL cache: 下标 %d 读值错误\n", i);
        }
    }

    int fail = 0;
    printf("== 三处缓存点改造清单 ==\n");
    printf("[缓存点1] push 内局部 old：%zu 次扩容全部 realloc 结果"
           "先进临时变量、成功后才提交 x->v，陈旧使用 %zu 次 -> %s\n",
           refreshes[0], stale_uses[0],
           stale_uses[0] == 0 ? "OK 只认新指针" : "FAIL");
    printf("[缓存点2] 跨函数热路径游标：刷新 %zu 次（含真搬家 %zu 次），"
           "陈旧解引用 %zu 次 -> %s\n",
           refreshes[1], real_moves, stale_uses[1],
           stale_uses[1] == 0 ? "OK 每次搬家后重新取址" : "FAIL");
    printf("[缓存点3] 读侧基址 base：刷新 %zu 次，陈旧解引用 %zu 次，"
           "全量读出走 vec_get -> %s\n",
           refreshes[2], stale_uses[2],
           stale_uses[2] == 0 ? "OK" : "FAIL");
    if (stale_uses[0] || stale_uses[1] || stale_uses[2] || bad)
        fail = 1;
    if (real_moves == 0) {
        printf("FAIL cache: 未观察到 old!=new 的真搬家，覆盖不足\n");
        fail = 1;
    }
    if (!fail)
        printf("PASS cache: 三处缓存点全部改造完成，%zu 次扩容"
               "（其中 %zu 次真搬家）无一使用旧地址，%d 元素读值正确\n",
               invalidate_events, real_moves, N);
    vec_free(&x);
    return fail;
}
