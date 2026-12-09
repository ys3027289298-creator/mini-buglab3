/*
 * callbackdel.c —— 可安全删除的事件回调注册表实现
 *
 * 并发模型（三条不变量）：
 *
 *  I.  状态机线性化：条目只有 ACTIVE / DELETED 两个业务状态。
 *      cbs_remove 在注册表锁内把状态原子翻成 DELETED、把条目挂入回收
 *      队列。cbs_emit / cbs_call_id 对“活动条目”的引用获取（refs++）
 *      也在同一把锁内扫描完成，因此与删除严格互斥：
 *        - 快照先于删除：调用方持有条目强引用，删除只摘状态，调用照跑；
 *        - 删除先于快照：扫描看不到 ACTIVE 条目，绝不会发起新调用。
 *      这保证“删掉之后回调不再被调用”，且一次广播里每个快照条目最多
 *      被调用一次（旧实现缩表/重复遍历导致的二次执行从结构上消失）。
 *
 *  II. 生命周期与引用计数：每个条目有一个 refs 计数。槽位/回收链路
 *      持有基础 1 份；每个在飞的派发快照多持 1 份，调用结束后释放。
 *      回收批次只有在 refs==1（没有任何在飞调用）时才调用 dtor 并
 *      释放条目与上下文；refs>1 时原样留在队列里等下一批。于是
 *      “正在执行的回调等它跑完再释放”成立，而删除路径本身不等。
 *
 *  III. 句柄代次：id = (generation << 32) | (slot + 1)。槽位被回收
 *      复用时代次递增，旧句柄的代次对不上，重复删除/过期句柄一律
 *      返回 CBS_E_NOTFOUND，第二次删除必然失败。
 *
 * 删除热路径（cbs_remove）只做：句柄解码、加锁、一次状态读/写、
 * 指针置空判定、计数、队尾入链、解锁——没有 malloc/free、没有等待，
 * 所以单次删除在 -O2 紧循环里是几十纳秒量级（验收 acceptance/cbs_stress.c
 * 的 lat 模式实测并出报告）。
 */
#define _POSIX_C_SOURCE 200809L

#include "callbackdel.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CBS_DEFAULT_BATCH 256u
#define CBS_CAP_MAX       ((size_t)1 << 20)

typedef struct cbs_entry {
    cbs_fn          fn;
    void           *ctx;
    cbs_dtor        dtor;
    _Atomic uint32_t state;     /* cbs_state_t */
    _Atomic uint32_t refs;      /* 基础 1 份（槽位）+ 在飞快照份数 */
    _Atomic uint64_t runs;      /* 该条目累计被调用次数 */
    uint64_t        id;         /* 对外句柄（含代次） */
    uint32_t        gen;        /* 槽位代次，冗余存一份便于校验 */
    uint32_t        slot;       /* 所在槽位 */
    struct cbs_entry *reap_next; /* 回收队列链表（由 r->mu 保护） */
} cbs_entry_t;

struct cbs_reg {
    pthread_mutex_t mu;

    cbs_entry_t **tab;          /* slot -> entry（墓碑条目在回收前仍留在槽里） */
    uint32_t     *slot_gen;     /* 每个槽位当前代次 */
    uint32_t     *free_slots;   /* 已回收、可复用的槽位栈 */
    size_t        alloc_cap;    /* 三个数组的当前容量 */
    size_t        slot_hi;      /* 从未用过的槽位上界 */
    size_t        nfree;        /* free_slots 中有效个数 */
    size_t        nactive;      /* ACTIVE 条目数 */

    cbs_entry_t *reap_head;     /* 待批量回收队列 */
    cbs_entry_t *reap_tail;

    _Atomic uint64_t inflight;  /* 正在回调内执行的调用数 */
    _Atomic uint64_t started;   /* 累计发起调用数 */
    _Atomic uint64_t done;      /* 累计完成调用数 */
    _Atomic uint64_t removed;   /* 累计成功删除次数 */
    _Atomic uint64_t reclaimed; /* 累计回收条目数 */
};

uint64_t cbs_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void entry_destroy(cbs_entry_t *e) {
    if (!e) return;
    if (e->dtor && e->ctx) e->dtor(e->ctx);
    free(e);
}

/* 派发快照引用的释放：refs 减 1。基础引用归槽位/回收链路，不在此释放。 */
static void entry_put_snapshot(cbs_entry_t *e) {
    atomic_fetch_sub_explicit(&e->refs, 1, memory_order_acq_rel);
}

/* 扩容一个数组（调用时持有 r->mu）。realloc 失败时原块保持有效。 */
static int grow_array(void **arr, size_t old_cap, size_t new_cap, size_t elem) {
    void *p = realloc(*arr, new_cap * elem);
    if (!p) return CBS_E_NOMEM;
    memset((char *)p + old_cap * elem, 0, (new_cap - old_cap) * elem);
    *arr = p;
    return CBS_OK;
}

/* 数组扩容（调用时持有 r->mu）。 */
static int grow_locked(cbs_reg *r, size_t need) {
    size_t nc = r->alloc_cap ? r->alloc_cap : 64;
    while (nc < need) {
        if (nc >= CBS_CAP_MAX) return CBS_E_FULL;
        nc <<= 1;
    }
    if (nc > CBS_CAP_MAX) nc = CBS_CAP_MAX;
    if (need > nc) return CBS_E_FULL;

    int rc;
    if ((rc = grow_array((void **)&r->tab, r->alloc_cap, nc, sizeof(*r->tab))) != CBS_OK)
        return rc;
    if ((rc = grow_array((void **)&r->slot_gen, r->alloc_cap, nc, sizeof(*r->slot_gen))) != CBS_OK)
        return rc;
    if ((rc = grow_array((void **)&r->free_slots, r->alloc_cap, nc, sizeof(*r->free_slots))) != CBS_OK)
        return rc;
    r->alloc_cap = nc;
    return CBS_OK;
}

cbs_reg *cbs_new(size_t capacity_hint) {
    cbs_reg *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    if (pthread_mutex_init(&r->mu, NULL) != 0) {
        free(r);
        return NULL;
    }
    size_t cap = 16;
    while (cap < capacity_hint && cap < CBS_CAP_MAX) cap <<= 1;
    if (capacity_hint > CBS_CAP_MAX) cap = CBS_CAP_MAX;

    r->tab = calloc(cap, sizeof(*r->tab));
    r->slot_gen = calloc(cap, sizeof(*r->slot_gen));
    r->free_slots = calloc(cap, sizeof(*r->free_slots));
    if (!r->tab || !r->slot_gen || !r->free_slots) {
        free(r->tab);
        free(r->slot_gen);
        free(r->free_slots);
        pthread_mutex_destroy(&r->mu);
        free(r);
        return NULL;
    }
    r->alloc_cap = cap;
    atomic_init(&r->inflight, 0);
    atomic_init(&r->started, 0);
    atomic_init(&r->done, 0);
    atomic_init(&r->removed, 0);
    atomic_init(&r->reclaimed, 0);
    return r;
}

void cbs_destroy(cbs_reg *r) {
    if (!r) return;
    /* 正常流程调用方已 join 所有派发线程；这里再兜底等一次在飞归零。 */
    (void)cbs_drain(r, 2000000000ull);

    pthread_mutex_lock(&r->mu);
    /* 回收队列里的条目同时仍挂在 tab 上（回收时才清槽），统一从 tab
     * 释放，避免重复 free。 */
    for (size_t i = 0; i < r->alloc_cap; i++) {
        if (r->tab[i]) {
            entry_destroy(r->tab[i]);
            r->tab[i] = NULL;
        }
    }
    r->reap_head = NULL;
    r->reap_tail = NULL;
    free(r->tab);
    free(r->slot_gen);
    free(r->free_slots);
    pthread_mutex_unlock(&r->mu);
    pthread_mutex_destroy(&r->mu);
    free(r);
}

/* 分配一个槽位并构造条目（调用时持有 r->mu）。 */
static int install_entry_locked(cbs_reg *r, cbs_fn fn, void *ctx,
                                cbs_dtor dtor, uint64_t forced_id,
                                cbs_entry_t **out, uint64_t *id_out) {
    uint32_t slot;
    uint32_t gen;

    if (forced_id != 0) {
        /* 恢复路径：句柄里的槽位/代次必须对应一个空槽。 */
        uint32_t s = (uint32_t)(forced_id & 0xffffffffu);
        uint32_t g = (uint32_t)(forced_id >> 32);
        if (s == 0 || g == 0) return CBS_E_PARAM;
        slot = s - 1;
        if (slot >= r->alloc_cap) {
            if (grow_locked(r, (size_t)slot + 1) != CBS_OK) return CBS_E_NOMEM;
        }
        if (r->tab[slot] != NULL) return CBS_E_STATE;
        gen = g;
        r->slot_gen[slot] = gen;
        if ((size_t)slot + 1 > r->slot_hi) r->slot_hi = (size_t)slot + 1;
    } else {
        if (r->nfree > 0) {
            slot = r->free_slots[--r->nfree];
        } else {
            slot = (uint32_t)r->slot_hi;
            if (grow_locked(r, r->slot_hi + 1) != CBS_OK) return CBS_E_FULL;
            r->slot_hi++;
        }
        gen = r->slot_gen[slot] + 1;
        if (gen == 0) gen = 1; /* 理论上不会 wrap */
        r->slot_gen[slot] = gen;
    }

    cbs_entry_t *e = calloc(1, sizeof(*e));
    if (!e) return CBS_E_NOMEM;
    e->fn = fn;
    e->ctx = ctx;
    e->dtor = dtor;
    e->gen = gen;
    e->slot = slot;
    e->id = ((uint64_t)gen << 32) | (uint64_t)(slot + 1);
    e->reap_next = NULL;
    atomic_init(&e->state, CBS_ST_ACTIVE);
    atomic_init(&e->refs, 1); /* 槽位基础引用 */
    atomic_init(&e->runs, 0);

    r->tab[slot] = e;
    r->nactive++;
    *out = e;
    if (id_out) *id_out = e->id;
    return CBS_OK;
}

int cbs_add(cbs_reg *r, cbs_fn fn, void *ctx, cbs_dtor dtor, uint64_t *id_out) {
    if (!r || !fn || !id_out) return CBS_E_PARAM;
    pthread_mutex_lock(&r->mu);
    cbs_entry_t *e = NULL;
    int rc = install_entry_locked(r, fn, ctx, dtor, 0, &e, id_out);
    pthread_mutex_unlock(&r->mu);
    return rc;
}

int cbs_restore(cbs_reg *r, uint64_t id, cbs_fn fn, void *ctx, cbs_dtor dtor) {
    if (!r || !fn || id == 0) return CBS_E_PARAM;
    pthread_mutex_lock(&r->mu);
    cbs_entry_t *e = NULL;
    int rc = install_entry_locked(r, fn, ctx, dtor, id, &e, NULL);
    pthread_mutex_unlock(&r->mu);
    return rc;
}

/* 按句柄解码并在锁内找到 ACTIVE 条目、取得一份快照引用。
 * 成功时返回 CBS_OK 且 *e 持有 +1 引用（调用方必须 entry_put_snapshot）。 */
static int acquire_locked(cbs_reg *r, uint64_t id, cbs_entry_t **e_out) {
    uint32_t slot1 = (uint32_t)(id & 0xffffffffu);
    uint32_t gen = (uint32_t)(id >> 32);
    if (slot1 == 0 || gen == 0) return CBS_E_NOTFOUND;
    size_t s = (size_t)slot1 - 1;
    if (s >= r->alloc_cap) return CBS_E_NOTFOUND;
    cbs_entry_t *e = r->tab[s];
    if (!e || e->id != id || e->gen != gen) return CBS_E_NOTFOUND;
    if (atomic_load_explicit(&e->state, memory_order_acquire) != CBS_ST_ACTIVE)
        return CBS_E_NOTFOUND;
    atomic_fetch_add_explicit(&e->refs, 1, memory_order_acq_rel);
    *e_out = e;
    return CBS_OK;
}

int cbs_remove(cbs_reg *r, uint64_t id) {
    if (!r || id == 0) return CBS_E_PARAM;

    uint32_t slot1 = (uint32_t)(id & 0xffffffffu);
    uint32_t gen = (uint32_t)(id >> 32);
    if (slot1 == 0 || gen == 0) return CBS_E_NOTFOUND;
    size_t s = (size_t)slot1 - 1;

    pthread_mutex_lock(&r->mu);
    if (s >= r->alloc_cap) {
        pthread_mutex_unlock(&r->mu);
        return CBS_E_NOTFOUND;
    }
    cbs_entry_t *e = r->tab[s];
    /* 未知 id、代次不符（槽位已复用）、或已是 DELETED 墓碑，都算失败。
     * 重复删除第二次必然走到这里返回 NOTFOUND。 */
    if (!e || e->id != id || e->gen != gen ||
        atomic_load_explicit(&e->state, memory_order_acquire) != CBS_ST_ACTIVE) {
        pthread_mutex_unlock(&r->mu);
        return CBS_E_NOTFOUND;
    }

    /* 线性化点：状态翻转。此后任何 acquire_locked 都不会再拿到它。 */
    atomic_store_explicit(&e->state, CBS_ST_DELETED, memory_order_release);
    r->nactive--;
    atomic_fetch_add_explicit(&r->removed, 1, memory_order_relaxed);

    /* 挂入批量回收队列（条目仍留在 tab 作为墓碑，基础引用不变）。 */
    e->reap_next = NULL;
    if (r->reap_tail) r->reap_tail->reap_next = e;
    else r->reap_head = e;
    r->reap_tail = e;

    pthread_mutex_unlock(&r->mu);
    return CBS_OK;
}

/* 在锁外执行一个已取得引用的条目，并维护对账计数。 */
static void invoke_entry(cbs_reg *r, cbs_entry_t *e, int event_id) {
    cbs_fn fn = e->fn;
    void *ctx = e->ctx;

    atomic_fetch_add_explicit(&r->inflight, 1, memory_order_acq_rel);
    atomic_fetch_add_explicit(&r->started, 1, memory_order_relaxed);

    fn(event_id, ctx);

    atomic_fetch_add_explicit(&e->runs, 1, memory_order_relaxed);
    /* 先减在飞、再加完成：在“全部回调都被门控挡住”的稳定采样点，
     * inflight 恰好等于正在执行的回调数；回调全部返回并 join 后
     * inflight=0、done=调用总数。 */
    atomic_fetch_sub_explicit(&r->inflight, 1, memory_order_acq_rel);
    atomic_fetch_add_explicit(&r->done, 1, memory_order_relaxed);

    entry_put_snapshot(e);
}

size_t cbs_emit(cbs_reg *r, int event_id) {
    if (!r) return 0;

    pthread_mutex_lock(&r->mu);
    size_t n = r->nactive;
    cbs_entry_t **snap = NULL;
    size_t k = 0;
    if (n > 0) {
        snap = malloc(n * sizeof(*snap));
        if (snap) {
            for (size_t i = 0; i < r->alloc_cap; i++) {
                cbs_entry_t *e = r->tab[i];
                if (e && atomic_load_explicit(&e->state, memory_order_acquire)
                           == CBS_ST_ACTIVE) {
                    atomic_fetch_add_explicit(&e->refs, 1, memory_order_acq_rel);
                    snap[k++] = e;
                }
            }
        }
    }
    pthread_mutex_unlock(&r->mu);

    if (!snap) return 0; /* OOM：本次不派发；调用方可据计数/日志发现 */

    for (size_t i = 0; i < k; i++) invoke_entry(r, snap[i], event_id);
    free(snap);
    return k;
}

int cbs_call_id(cbs_reg *r, uint64_t id, int event_id) {
    if (!r) return CBS_E_PARAM;
    cbs_entry_t *e = NULL;
    pthread_mutex_lock(&r->mu);
    int rc = acquire_locked(r, id, &e);
    pthread_mutex_unlock(&r->mu);
    if (rc != CBS_OK) return rc;

    invoke_entry(r, e, event_id); /* invoke_entry 内部释放快照引用 */
    return CBS_OK;
}

size_t cbs_reap(cbs_reg *r, size_t max) {
    if (!r) return 0;
    if (max == 0) max = CBS_DEFAULT_BATCH;
    if (max > CBS_CAP_MAX) max = CBS_CAP_MAX;

    /* 先在锁内把本批最多 max 个条目从队列摘下。 */
    pthread_mutex_lock(&r->mu);
    cbs_entry_t *batch_head = NULL, *batch_tail = NULL;
    size_t examined = 0;
    while (examined < max && r->reap_head) {
        cbs_entry_t *e = r->reap_head;
        r->reap_head = e->reap_next;
        if (!r->reap_head) r->reap_tail = NULL;
        e->reap_next = NULL;
        if (!batch_head) batch_head = e;
        else batch_tail->reap_next = e;
        batch_tail = e;
        examined++;
    }
    pthread_mutex_unlock(&r->mu);

    /* 锁外逐个判定：refs>1 说明还有在飞派发，留到下一批；
     * refs==1 只剩槽位基础引用，摘槽后释放。 */
    cbs_entry_t *busy_head = NULL, *busy_tail = NULL;
    size_t reaped = 0;
    for (cbs_entry_t *e = batch_head; e; ) {
        cbs_entry_t *next = e->reap_next;
        e->reap_next = NULL;
        if (atomic_load_explicit(&e->refs, memory_order_acquire) > 1) {
            if (!busy_head) busy_head = e;
            else busy_tail->reap_next = e;
            busy_tail = e;
        } else {
            uint32_t slot = e->slot;
            pthread_mutex_lock(&r->mu);
            /* 先摘槽位并回收槽号：此后任何经 tab/句柄的查找都到不了 e。 */
            r->tab[slot] = NULL;
            if (r->nfree < r->alloc_cap) r->free_slots[r->nfree++] = slot;
            pthread_mutex_unlock(&r->mu);

            entry_destroy(e);
            atomic_fetch_add_explicit(&r->reclaimed, 1, memory_order_relaxed);
            reaped++;
        }
        e = next;
    }

    /* 仍忙的条目重新挂回回收队列尾部，等下一批。 */
    if (busy_head) {
        pthread_mutex_lock(&r->mu);
        if (r->reap_tail) r->reap_tail->reap_next = busy_head;
        else r->reap_head = busy_head;
        r->reap_tail = busy_tail;
        pthread_mutex_unlock(&r->mu);
    }
    return reaped;
}

int cbs_drain(cbs_reg *r, uint64_t timeout_ns) {
    if (!r) return CBS_E_PARAM;
    uint64_t deadline = cbs_now_ns() + timeout_ns;
    for (;;) {
        if (atomic_load_explicit(&r->inflight, memory_order_acquire) == 0)
            return CBS_OK;
        if (timeout_ns != 0 && cbs_now_ns() >= deadline)
            return CBS_E_TIMEOUT;
        struct timespec ts = {0, 1000000}; /* 1ms */
        nanosleep(&ts, NULL);
    }
}

size_t cbs_active_count(cbs_reg *r) {
    if (!r) return 0;
    pthread_mutex_lock(&r->mu);
    size_t n = r->nactive;
    pthread_mutex_unlock(&r->mu);
    return n;
}

size_t cbs_queued_count(cbs_reg *r) {
    if (!r) return 0;
    pthread_mutex_lock(&r->mu);
    size_t n = 0;
    for (cbs_entry_t *e = r->reap_head; e; e = e->reap_next) n++;
    pthread_mutex_unlock(&r->mu);
    return n;
}

uint64_t cbs_inflight_count(cbs_reg *r) {
    return r ? atomic_load_explicit(&r->inflight, memory_order_acquire) : 0;
}
uint64_t cbs_done_count(cbs_reg *r) {
    return r ? atomic_load_explicit(&r->done, memory_order_acquire) : 0;
}
uint64_t cbs_started_count(cbs_reg *r) {
    return r ? atomic_load_explicit(&r->started, memory_order_acquire) : 0;
}
uint64_t cbs_removed_count(cbs_reg *r) {
    return r ? atomic_load_explicit(&r->removed, memory_order_acquire) : 0;
}
uint64_t cbs_reclaimed_count(cbs_reg *r) {
    return r ? atomic_load_explicit(&r->reclaimed, memory_order_acquire) : 0;
}

int cbs_status(cbs_reg *r, uint64_t id, int *state_out, uint64_t *runs_out) {
    if (!r || id == 0) return CBS_E_PARAM;
    uint32_t slot1 = (uint32_t)(id & 0xffffffffu);
    uint32_t gen = (uint32_t)(id >> 32);
    if (slot1 == 0 || gen == 0) return CBS_E_NOTFOUND;
    size_t s = (size_t)slot1 - 1;

    pthread_mutex_lock(&r->mu);
    int rc = CBS_OK;
    cbs_entry_t *e = (s < r->alloc_cap) ? r->tab[s] : NULL;
    if (!e || e->id != id || e->gen != gen) {
        rc = CBS_E_NOTFOUND;
    } else {
        if (state_out)
            *state_out = (int)atomic_load_explicit(&e->state, memory_order_acquire);
        if (runs_out)
            *runs_out = atomic_load_explicit(&e->runs, memory_order_relaxed);
    }
    pthread_mutex_unlock(&r->mu);
    return rc;
}
