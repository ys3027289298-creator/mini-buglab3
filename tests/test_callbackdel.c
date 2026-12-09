/*
 * test_callbackdel.c —— callbackdel 模块的仓库内回归测试
 *
 * 旧测试只演示“回调里把 n-- 会漏掉后面的回调”。重做后的注册表用
 * 快照派发 + 状态机删除，本测试固定四个回归点：
 *   1. 回调在派发中删除自己：同一次广播里排在后面的回调仍然被调用
 *      （旧实现漏调 normal 的缺陷）；
 *   2. 删除自己的回调在本次广播中恰好执行一次，不出现二次执行；
 *   3. 对同一 id 的第二次删除返回 CBS_E_NOTFOUND；
 *   4. 全部删除后再广播，调用数为 0。
 * 详细的万档/万次竞态/40ns 指标在 acceptance/ 下。
 */
#include <stdio.h>
#include <stdatomic.h>

#include "callbackdel.h"

static _Atomic int g_normal_runs = 0;

static void normal_cb(int event_id, void *ctx) {
    (void)event_id;
    (void)ctx;
    atomic_fetch_add_explicit(&g_normal_runs, 1, memory_order_relaxed);
}

typedef struct {
    cbs_reg      *reg;
    uint64_t      self_id;
    _Atomic int   self_runs;
} self_ctx_t;

static void self_remove_cb(int event_id, void *ctx) {
    (void)event_id;
    self_ctx_t *sc = (self_ctx_t *)ctx;
    atomic_fetch_add_explicit(&sc->self_runs, 1, memory_order_relaxed);
    int rc = cbs_remove(sc->reg, sc->self_id);
    if (rc != CBS_OK)
        printf("callbackdel: self-remove unexpected rc=%d\n", rc);
    printf("callbackdel: self callback ran (event=%d), removed id=%llu\n",
           event_id, (unsigned long long)sc->self_id);
}

int main(void) {
    setbuf(stdout, NULL);
    int failures = 0;

    cbs_reg *r = cbs_new(8);
    if (!r) {
        printf("callbackdel: cbs_new failed\n");
        return 1;
    }

    uint64_t id_self = 0, id_normal = 0;
    self_ctx_t sc = {0};
    sc.reg = r;

    if (cbs_add(r, self_remove_cb, &sc, NULL, &id_self) != CBS_OK) {
        printf("callbackdel: add self failed\n");
        return 1;
    }
    if (cbs_add(r, normal_cb, NULL, NULL, &id_normal) != CBS_OK) {
        printf("callbackdel: add normal failed\n");
        return 1;
    }
    sc.self_id = id_self;

    size_t fired = cbs_emit(r, 1);
    printf("callbackdel: first emit dispatched %zu callbacks\n", fired);
    if (fired != 2) {
        printf("FAIL: snapshot should dispatch 2, got %zu\n", fired);
        failures++;
    }
    if (atomic_load(&sc.self_runs) != 1) {
        printf("FAIL: self callback runs=%d\n", atomic_load(&sc.self_runs));
        failures++;
    }
    if (atomic_load(&g_normal_runs) != 1) {
        printf("FAIL: normal callback runs=%d (old iteration bug: missed)\n",
               atomic_load(&g_normal_runs));
        failures++;
    }

    int rc_second = cbs_remove(r, id_self);
    printf("callbackdel: second remove of self id -> rc=%d (%s)\n",
           rc_second, rc_second == CBS_E_NOTFOUND ? "expected NOTFOUND"
                                                  : "UNEXPECTED");
    if (rc_second != CBS_E_NOTFOUND) failures++;

    /* self 已删除：再广播只能调到仍 ACTIVE 的 normal 一次。 */
    fired = cbs_emit(r, 2);
    if (fired != 1 || atomic_load(&g_normal_runs) != 2 ||
        atomic_load(&sc.self_runs) != 1) {
        printf("FAIL: after delete: fired=%zu normal_runs=%d self_runs=%d\n",
               fired, atomic_load(&g_normal_runs),
               atomic_load(&sc.self_runs));
        failures++;
    }

    if (cbs_remove(r, id_normal) != CBS_OK) {
        printf("FAIL: remove normal failed\n");
        failures++;
    }
    fired = cbs_emit(r, 3);
    if (fired != 0) {
        printf("FAIL: emit after all removed dispatched %zu\n", fired);
        failures++;
    }

    size_t reaped = cbs_reap(r, 0);
    printf("callbackdel: reaped %zu retired entries\n", reaped);

    cbs_destroy(r);

    if (failures) {
        printf("callbackdel: %d CHECK(S) FAILED\n", failures);
        return 1;
    }
    printf("callbackdel: all regression checks passed\n");
    return 0;
}
