/*
 * cbs_contract.c —— callbackdel 契约验收驱动
 *
 * 子命令：
 *   sweep <Nmax>            对 N=1..Nmax 每一stri档做 R1/R3 语义检查
 *                           （注册 N、删第一个且第二次必须失败、一次广播
 *                           只调用其余 N-1 个、被删者零调用）。
 *   tiers [--thread-max K]  关键档位（含 1 与 10000）做线程化对账：
 *                           N 个回调各占一个线程并发在飞，门控采样
 *                           “执行中 + 已完成 == N”，并在回调在飞时
 *                           删除该回调（R2/R3），错峰放行后全部恰好一次。
 *   life [--iters L]        确定性生命周期：回调阻塞在门控上时删除，
 *                           验证删除不等待、二次删除失败、上下文在回调
 *                           返回前有效、回收批次在引用归零后才释放。
 *
 * 退出码：0 全部通过；1 有违约；2 用法/环境错误。
 */
#include "cbs_util.h"

#include <errno.h>
#include <unistd.h>

/* ---------------- sweep：逐档语义 ---------------- */

static void sweep_cb(int event_id, void *ctx) {
    (void)event_id;
    atomic_fetch_add_explicit((_Atomic uint64_t *)ctx, 1, memory_order_relaxed);
}

static int run_sweep(int nmax) {
    printf("== contract sweep: N=1..%d every tier ==\n", nmax);
    uint64_t t0 = cbs_now_ns();
    for (int n = 1; n <= nmax; n++) {
        cbs_reg *r = cbs_new((size_t)n);
        if (!r) { RECORD_FAIL("cbs_new(%d) returned NULL", n); return 2; }

        uint64_t *ids = malloc((size_t)n * sizeof(*ids));
        _Atomic uint64_t *cnt = calloc((size_t)n, sizeof(*cnt));
        if (!ids || !cnt) { RECORD_FAIL("oom at n=%d", n); return 2; }

        for (int i = 0; i < n; i++) {
            int rc = cbs_add(r, sweep_cb, &cnt[i], NULL, &ids[i]);
            CHECK(rc == CBS_OK, "n=%d add[%d] rc=%d", n, i, rc);
        }

        int rc1 = cbs_remove(r, ids[0]);
        CHECK(rc1 == CBS_OK, "n=%d first remove rc=%d", n, rc1);
        int rc2 = cbs_remove(r, ids[0]);
        CHECK(rc2 == CBS_E_NOTFOUND, "n=%d second remove rc=%d", n, rc2);

        size_t fired = cbs_emit(r, 100 + n);
        CHECK(fired == (size_t)(n - 1), "n=%d emit fired=%zu expected %d",
              n, fired, n - 1);

        CHECK(atomic_load_explicit(&cnt[0], memory_order_acquire) == 0,
              "n=%d deleted callback was invoked %llu times", n,
              (unsigned long long)atomic_load(&cnt[0]));
        for (int i = 1; i < n; i++) {
            uint64_t c = atomic_load_explicit(&cnt[i], memory_order_acquire);
            CHECK(c == 1, "n=%d cb[%d] runs=%llu expected 1", n, i,
                  (unsigned long long)c);
        }

        /* 小档位额外验证：全部删除后广播为零。 */
        if (n <= 256) {
            for (int i = 1; i < n; i++) {
                int rc = cbs_remove(r, ids[i]);
                CHECK(rc == CBS_OK, "n=%d remove[%d] rc=%d", n, i, rc);
            }
            CHECK(cbs_emit(r, 9) == 0, "n=%d emit after all-delete != 0", n);
        }

        cbs_reap(r, 0);
        cbs_destroy(r);
        free(ids);
        free(cnt);

        if (n % 1000 == 0)
            printf("  sweep %d/%d failures=%d elapsed=%.2fs\n", n, nmax,
                   failures_total(), (cbs_now_ns() - t0) / 1e9);
        if (failures_total() > 0 && n > 64) {
            /* 尽早失败但仍让当前档跑完 */
        }
    }
    uint64_t dt = cbs_now_ns() - t0;
    printf("SWEEP_DONE nmax=%d failures=%d elapsed_ms=%llu\n", nmax,
           failures_total(), (unsigned long long)(dt / 1000000));
    return failures_total() ? 1 : 0;
}

/* ---------------- tiers：线程化对账 + 在飞删除 ---------------- */

#define TIER_MAGIC 0x51A7C0DE5EED0001ULL

typedef struct {
    uint64_t        magic;
    _Atomic int     phase;   /* 0 未进入；1 正在回调中；2 已返回 */
    _Atomic uint64_t runs;
    gate_t         *gate;
} tier_ctx_t;

static _Atomic uint64_t g_tier_dtors = 0;

static void tier_cb(int event_id, void *ctxp) {
    (void)event_id;
    tier_ctx_t *c = ctxp;
    CHECK(c->magic == TIER_MAGIC, "tier ctx magic corrupted on entry");
    atomic_store_explicit(&c->phase, 1, memory_order_release);
    atomic_fetch_add_explicit(&c->runs, 1, memory_order_relaxed);
    gate_wait(c->gate);
    CHECK(c->magic == TIER_MAGIC, "tier ctx magic corrupted after gate");
    atomic_store_explicit(&c->phase, 2, memory_order_release);
}

static void tier_dtor(void *ctxp) {
    tier_ctx_t *c = ctxp;
    atomic_fetch_add_explicit(&g_tier_dtors, 1, memory_order_relaxed);
    memset(c, 0xAB, sizeof(*c));
    free(c);
}

typedef struct {
    cbs_reg  *r;
    uint64_t  id;
} worker_arg_t;

static void *tier_worker(void *arg) {
    worker_arg_t *a = arg;
    int rc = cbs_call_id(a->r, a->id, 777);
    if (rc != CBS_OK) RECORD_FAIL("tier worker call_id rc=%d id=%llu", rc,
                                  (unsigned long long)a->id);
    return NULL;
}

static int phase_count(tier_ctx_t **cs, int n, int phase) {
    int k = 0;
    for (int i = 0; i < n; i++)
        if (atomic_load_explicit(&cs[i]->phase, memory_order_acquire) == phase)
            k++;
    return k;
}

typedef struct { cbs_reg *r; uint64_t want; } inflight_pred_t;
static int pred_inflight(void *arg) {
    inflight_pred_t *p = arg;
    return cbs_inflight_count(p->r) == p->want;
}
typedef struct { cbs_reg *r; uint64_t want; } done_pred_t;
static int pred_done(void *arg) {
    done_pred_t *p = arg;
    return cbs_done_count(p->r) >= p->want;
}

static int run_one_tier(int n, int thread_max) {
    int nth = n < thread_max ? n : thread_max;
    /* 线程数受限时，对账以 nth 个并发在飞为一档：只让前 nth 个回调
     * 走线程化门控，其余做普通语义检查。这样 sanitizer 构建也能覆盖
     * 大 N 的表规模，而线程数保持可控。 */
    int threaded = nth;
    printf("-- tier N=%d (threaded=%d) --\n", n, threaded);

    cbs_reg *r = cbs_new((size_t)n);
    CHECK(r != NULL, "cbs_new(%d) NULL", n);

    uint64_t *ids = malloc((size_t)n * sizeof(*ids));
    tier_ctx_t **cs = calloc((size_t)n, sizeof(*cs));
    gate_t *gates = calloc((size_t)threaded > 0 ? (size_t)threaded : 1,
                            sizeof(*gates));
    pthread_t *ths = calloc((size_t)threaded > 0 ? (size_t)threaded : 1,
                            sizeof(*ths));
    worker_arg_t *args = calloc((size_t)threaded > 0 ? (size_t)threaded : 1,
                                sizeof(*args));
    CHECK(ids && cs && gates && ths && args, "tier N=%d oom", n);

    atomic_store(&g_tier_dtors, 0);
    for (int i = 0; i < n; i++) {
        cs[i] = calloc(1, sizeof(*cs[i]));
        CHECK(cs[i] != NULL, "tier ctx oom i=%d", i);
        cs[i]->magic = TIER_MAGIC;
        cs[i]->phase = 0;
        cs[i]->gate = (i < threaded) ? &gates[i] : NULL;
        int rc = cbs_add(r, tier_cb, cs[i], tier_dtor, &ids[i]);
        CHECK(rc == CBS_OK, "tier add[%d] rc=%d", i, rc);
    }
    for (int i = 0; i < threaded; i++) gate_init(&gates[i]);

    /* R1/R3 的逐档覆盖由 sweep 子命令对 N=1..10000 全量执行；
     * 本档专注线程化对账与“在飞时删除”的交错取证。 */

    /* 线程化对账：前 threaded 个回调各自一个线程，全部阻塞在门控里。 */
    for (int i = 0; i < threaded; i++) {
        args[i].r = r;
        args[i].id = ids[i];
        int prc = pthread_create(&ths[i], NULL, tier_worker, &args[i]);
        CHECK(prc == 0, "pthread_create i=%d rc=%d", i, prc);
    }

    inflight_pred_t ip = {r, (uint64_t)threaded};
    CHECK(wait_until(pred_inflight, &ip, 60ull * 1000000000ull),
          "tier N=%d timed out waiting inflight=%d (now=%llu)", n, threaded,
          (unsigned long long)cbs_inflight_count(r));
    CHECK(phase_count(cs, threaded, 1) == threaded,
          "tier N=%d phase1=%d expected %d", n, phase_count(cs, threaded, 1),
          threaded);
    CHECK(cbs_done_count(r) == 0, "tier N=%d done=%llu while all blocked", n,
          (unsigned long long)cbs_done_count(r));
    /* 对账式 1：执行中 + 已完成 == 回调总数（本档线程化子集）。 */
    int p1 = phase_count(cs, threaded, 1);
    int p2 = phase_count(cs, threaded, 2);
    CHECK(p1 + p2 == threaded, "tier N=%d lifecycle sum %d+%d != %d", n, p1,
          p2, threaded);
    CHECK((uint64_t)p1 == cbs_inflight_count(r),
          "tier N=%d lib inflight=%llu but phase1=%d", n,
          (unsigned long long)cbs_inflight_count(r), p1);

    /* 在回调 0 正在执行时删除它：第一次成功、第二次必须失败；
     * 其上下文在门控阻塞期间必须仍然完好（R2/R3 的直接取证）。 */
    int rc_del = cbs_remove(r, ids[0]);
    CHECK(rc_del == CBS_OK, "tier N=%d in-flight remove[0] rc=%d", n, rc_del);
    int rc_del2 = cbs_remove(r, ids[0]);
    CHECK(rc_del2 == CBS_E_NOTFOUND,
          "tier N=%d in-flight double remove rc=%d", n, rc_del2);
    CHECK(cs[0]->magic == TIER_MAGIC, "tier N=%d in-flight ctx[0] released early",
          n);

    /* 错峰放行前一半（含 0），让它们完成；后一半继续阻塞。 */
    int k = threaded / 2;
    for (int i = 0; i < k; i++) gate_release(&gates[i]);
    done_pred_t dp = {r, (uint64_t)k};
    CHECK(wait_until(pred_done, &dp, 30ull * 1000000000ull),
          "tier N=%d timed out waiting done>=%d (done=%llu)", n, k,
          (unsigned long long)cbs_done_count(r));
    int p2b = phase_count(cs, threaded, 2);
    int p1b = phase_count(cs, threaded, 1);
    CHECK(p2b >= k, "tier N=%d released half: phase2=%d want %d", n, p2b, k);
    CHECK(p1b + p2b == threaded, "tier N=%d staggered lifecycle sum broken", n);
    CHECK(cbs_inflight_count(r) == (uint64_t)(threaded - k),
          "tier N=%d staggered inflight=%llu want %d", n,
          (unsigned long long)cbs_inflight_count(r), threaded - k);
    CHECK(atomic_load(&cs[0]->runs) == 1,
          "tier N=%d in-flight-deleted cb[0] runs=%llu (must be exactly 1)",
          n, (unsigned long long)atomic_load(&cs[0]->runs));

    /* 放行剩余，join 全部，终态对账。 */
    for (int i = k; i < threaded; i++) gate_release(&gates[i]);
    for (int i = 0; i < threaded; i++) pthread_join(ths[i], NULL);

    CHECK(phase_count(cs, threaded, 2) == threaded,
          "tier N=%d final phase2=%d", n, phase_count(cs, threaded, 2));
    CHECK(cbs_inflight_count(r) == 0, "tier N=%d final inflight=%llu", n,
          (unsigned long long)cbs_inflight_count(r));
    CHECK(cbs_done_count(r) == (uint64_t)threaded,
          "tier N=%d final done=%llu want %d", n,
          (unsigned long long)cbs_done_count(r), threaded);
    CHECK(cbs_started_count(r) == (uint64_t)threaded,
          "tier N=%d started=%llu want %d", n,
          (unsigned long long)cbs_started_count(r), threaded);
    for (int i = 0; i < threaded; i++)
        CHECK(atomic_load(&cs[i]->runs) == 1,
              "tier N=%d cb[%d] runs=%llu != 1 (double execution?)", n, i,
              (unsigned long long)atomic_load(&cs[i]->runs));

    /* 清理：删除剩余 ACTIVE 条目（ids[0] 已在回调在飞时删除），
     * 批量回收，所有带 dtor 的上下文都应被释放恰好一次。 */
    for (int i = 1; i < n; i++) {
        int rc = cbs_remove(r, ids[i]);
        CHECK(rc == CBS_OK, "tier N=%d cleanup remove[%d] rc=%d", n, i, rc);
    }
    size_t reaped = 0;
    for (;;) {
        size_t got = cbs_reap(r, 4096);
        reaped += got;
        if (got == 0) break;
    }
    CHECK(reaped == (size_t)n, "tier N=%d reaped=%zu want %d", n, reaped, n);
    CHECK(atomic_load(&g_tier_dtors) == (uint64_t)n,
          "tier N=%d dtors=%llu want %d", n,
          (unsigned long long)atomic_load(&g_tier_dtors), n);
    CHECK(cbs_reclaimed_count(r) == (uint64_t)n,
          "tier N=%d reclaimed counter=%llu", n,
          (unsigned long long)cbs_reclaimed_count(r));

    for (int i = 0; i < threaded; i++) gate_destroy(&gates[i]);
    cbs_destroy(r);
    free(gates);
    free(ths);
    free(args);
    free(ids);
    /* cs[i] 已由 dtor 释放；cs 指针数组本身释放。 */
    free(cs);
    printf("TIER_OK N=%d threaded=%d failures=%d\n", n, threaded,
           failures_total());
    return failures_total() ? 1 : 0;
}

static int run_tiers(int thread_max) {
    static const int sizes[] = {1, 2, 3, 4, 8, 16, 32, 64, 128, 256,
                                512, 1024, 2048, 4096, 8192, 10000};
    printf("== contract tiers (thread_max=%d) ==\n", thread_max);
    int rc = 0;
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        int before = failures_total();
        if (run_one_tier(sizes[i], thread_max) != 0) rc = 1;
        if (failures_total() == before)
            printf("TIER_PASS size=%d\n", sizes[i]);
    }
    printf("TIERS_DONE failures=%d rc=%d\n", failures_total(), rc);
    return rc;
}

/* ---------------- life：确定性生命周期 ---------------- */

#define LIFE_MAGIC 0x1FE5BAB5EED0002ULL

typedef struct {
    uint64_t        magic;
    _Atomic int     entered;
    _Atomic uint64_t runs;
    gate_t         *gate;
} life_ctx_t;

static _Atomic uint64_t g_life_dtors = 0;

static void life_cb(int event_id, void *ctxp) {
    (void)event_id;
    life_ctx_t *c = ctxp;
    CHECK(c->magic == LIFE_MAGIC, "life magic entry corrupted");
    atomic_store_explicit(&c->entered, 1, memory_order_release);
    atomic_fetch_add_explicit(&c->runs, 1, memory_order_relaxed);
    gate_wait(c->gate);
    CHECK(c->magic == LIFE_MAGIC, "life magic after gate corrupted (early free?)");
}

static void life_dtor(void *ctxp) {
    life_ctx_t *c = ctxp;
    atomic_fetch_add_explicit(&g_life_dtors, 1, memory_order_relaxed);
    memset(c, 0xAB, sizeof(*c));
    free(c);
}

static void *life_worker(void *arg) {
    worker_arg_t *a = arg;
    int rc = cbs_call_id(a->r, a->id, 31337);
    if (rc != CBS_OK) RECORD_FAIL("life worker call_id rc=%d", rc);
    return NULL;
}

typedef struct { life_ctx_t *c; } entered_pred_t;
static int pred_entered(void *arg) {
    life_ctx_t *c = ((entered_pred_t *)arg)->c;
    return atomic_load_explicit(&c->entered, memory_order_acquire) != 0;
}

static int run_life(int iters, uint64_t max_remove_ns) {
    printf("== life: %d delete-while-in-flight iterations (remove sanity "
           "limit %llu ns) ==\n", iters, (unsigned long long)max_remove_ns);
    cbs_reg *r = cbs_new(16);
    atomic_store(&g_life_dtors, 0);
    uint64_t worst_remove_ns = 0;
    for (int it = 0; it < iters; it++) {
        life_ctx_t *c = calloc(1, sizeof(*c));
        gate_t gate;
        gate_init(&gate);
        c->magic = LIFE_MAGIC;
        c->gate = &gate;

        uint64_t id = 0;
        int rc = cbs_add(r, life_cb, c, life_dtor, &id);
        CHECK(rc == CBS_OK, "life add rc=%d", rc);

        worker_arg_t wa = {r, id};
        pthread_t th;
        CHECK(pthread_create(&th, NULL, life_worker, &wa) == 0,
              "life pthread_create");
        entered_pred_t ep = {c};
        CHECK(wait_until(pred_entered, &ep, 10ull * 1000000000ull),
              "life iter=%d callback never entered", it);

        uint64_t t0 = cbs_now_ns();
        int rc1 = cbs_remove(r, id);
        uint64_t t1 = cbs_now_ns();
        uint64_t dt = t1 - t0;
        if (dt > worst_remove_ns) worst_remove_ns = dt;
        CHECK(rc1 == CBS_OK, "life iter=%d first remove rc=%d", it, rc1);
        int rc2 = cbs_remove(r, id);
        CHECK(rc2 == CBS_E_NOTFOUND, "life iter=%d second remove rc=%d", it, rc2);
        CHECK(dt < max_remove_ns,
              "life iter=%d remove took %llu ns, sanity limit %llu "
              "(preemption under sanitizer/load is not a blocking wait)",
              it, (unsigned long long)dt, (unsigned long long)max_remove_ns);

        CHECK(atomic_load(&c->runs) == 1, "life iter=%d runs=%llu", it,
              (unsigned long long)atomic_load(&c->runs));
        CHECK(c->magic == LIFE_MAGIC, "life iter=%d ctx invalid while in flight", it);
        CHECK(cbs_reap(r, 0) == 0, "life iter=%d reaped in-flight entry early", it);
        CHECK(atomic_load(&g_life_dtors) == (uint64_t)it,
              "life iter=%d dtor fired early: %llu", it,
              (unsigned long long)atomic_load(&g_life_dtors));

        gate_release(&gate);
        pthread_join(th, NULL);

        CHECK(atomic_load(&c->runs) == 1,
              "life iter=%d callback executed %llu times (double execution)", it,
              (unsigned long long)atomic_load(&c->runs));
        size_t rp = cbs_reap(r, 0);
        CHECK(rp == 1, "life iter=%d reap returned %zu want 1", it, rp);
        CHECK(atomic_load(&g_life_dtors) == (uint64_t)(it + 1),
              "life iter=%d dtor count %llu want %d", it,
              (unsigned long long)atomic_load(&g_life_dtors), it + 1);

        gate_destroy(&gate);
        /* c 已被 dtor 释放并毒化，不再访问。 */
    }
    cbs_destroy(r);
    printf("LIFE_DONE iters=%d failures=%d worst_remove_sample_ns=%llu "
           "sanity_limit=%llu\n", iters, failures_total(),
           (unsigned long long)worst_remove_ns,
           (unsigned long long)max_remove_ns);
    return failures_total() ? 1 : 0;
}

static int arg_int(int argc, char **argv, const char *key, int def) {
    for (int i = 0; i < argc - 1; i++)
        if (strcmp(argv[i], key) == 0) return atoi(argv[i + 1]);
    return def;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
                "usage: %s sweep <Nmax> | tiers [--thread-max K] | life "
                "[--iters L]\n", argv[0]);
        return 2;
    }
    int rc = 0;
    if (strcmp(argv[1], "sweep") == 0) {
        int nmax = argc > 2 ? atoi(argv[2]) : 10000;
        if (nmax < 1 || nmax > 100000) {
            fprintf(stderr, "bad Nmax\n");
            return 2;
        }
        rc = run_sweep(nmax);
    } else if (strcmp(argv[1], "tiers") == 0) {
        rc = run_tiers(arg_int(argc, argv, "--thread-max", 10000));
    } else if (strcmp(argv[1], "life") == 0) {
        rc = run_life(arg_int(argc, argv, "--iters", 2000),
                      (uint64_t)arg_int(argc, argv, "--max-remove-ns",
                                        200000000));
    } else {
        fprintf(stderr, "unknown subcommand '%s'\n", argv[1]);
        return 2;
    }
    printf("CONTRACT_EXIT rc=%d failures=%d\n", rc, failures_total());
    return rc ? 1 : 0;
}
