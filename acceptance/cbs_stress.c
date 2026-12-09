/*
 * cbs_stress.c —— callbackdel 大规模竞态与延迟验收驱动
 *
 * 子命令：
 *   delete10k [--scale N] [--work W]
 *       N 个条目各做一次“单播调用 vs 删除”的并发回合：调用线程与删除
 *       线程同时启动，删除线程随后再删一次。断言每个条目最多被执行
 *       一次（double_exec 必须为 0）、第一次删除成功、第二次必失败。
 *       N=10000 即题目“连续删一万次没有一次二次执行”。
 *
 *   dblrace [--scale N]
 *       每个 id 两个线程同时删除，断言恰好一个成功、一个 NOTFOUND。
 *
 *   emit-storm [--seconds S] [--emitters E] [--deleters D] [--scale N]
 *       多轮“注册 N -> 多线程广播 -> 多线程删空 -> 回收 -> 销毁”，
 *       回调带魔数校验；任何释放后调用/上下文损坏都会计数，配合
 *       ASan/TSan 构建可直接抓 UAF/数据竞争。
 *
 *   lat [--scale N] [--trials T] [--gate-ns G] [--pin CPU]
 *       逐次 clock_gettime 测量 cbs_remove 延迟分布（纳秒），
 *       中位数超过 gate（默认 40ns）则退出码 1。
 *
 * 退出码：0 通过；1 有违约/超预算；2 用法错误。
 */
#include "cbs_util.h"

#include <errno.h>
#include <unistd.h>

/* ---------------- 通用上下文 ---------------- */

#define STRESS_MAGIC 0x57A355E550000003ULL

typedef struct {
    uint64_t        magic;
    _Atomic uint64_t runs;
    unsigned        work;   /* 回调内自旋节拍，拉大竞态窗口 */
} st_ctx_t;

static _Atomic uint64_t g_corrupt = 0;

static void st_cb(int event_id, void *ctxp) {
    (void)event_id;
    st_ctx_t *c = ctxp;
    if (c->magic != STRESS_MAGIC) {
        atomic_fetch_add_explicit(&g_corrupt, 1, memory_order_relaxed);
        return;
    }
    atomic_fetch_add_explicit(&c->runs, 1, memory_order_relaxed);
    for (unsigned i = 0; i < c->work; i++) {
#if defined(__x86_64__)
        __asm__ __volatile__("pause" ::: "memory");
#else
        sched_yield();
#endif
    }
    if (c->magic != STRESS_MAGIC)
        atomic_fetch_add_explicit(&g_corrupt, 1, memory_order_relaxed);
}

static void st_dtor(void *ctxp) {
    free(ctxp);
}

/* ---------------- delete10k ---------------- */

typedef struct {
    cbs_reg *r;
    uint64_t id;
    st_ctx_t *c;
    int      call_rc;
    int      rm1_rc;
    int      rm2_rc;
} episode_t;

static void *ep_caller(void *arg) {
    episode_t *e = arg;
    e->call_rc = cbs_call_id(e->r, e->id, 2026);
    return NULL;
}

static void *ep_deleter(void *arg) {
    episode_t *e = arg;
    e->rm1_rc = cbs_remove(e->r, e->id);
    e->rm2_rc = cbs_remove(e->r, e->id);
    return NULL;
}

static int run_delete10k(int n, unsigned work) {
    printf("== stress delete10k: N=%d work=%u ==\n", n, work);
    cbs_reg *r = cbs_new((size_t)n);
    CHECK(r != NULL, "cbs_new NULL");

    uint64_t called_once = 0, called_zero = 0, double_exec = 0;
    uint64_t rm_ok = 0, rm_second_fail = 0, call_notfound = 0;
    uint64_t t0 = cbs_now_ns();

    for (int i = 0; i < n; i++) {
        st_ctx_t *c = calloc(1, sizeof(*c));
        c->magic = STRESS_MAGIC;
        c->work = work;
        uint64_t id = 0;
        int rc = cbs_add(r, st_cb, c, st_dtor, &id);
        CHECK(rc == CBS_OK, "episode %d add rc=%d", i, rc);

        episode_t ep = {r, id, c, 999, 999, 999};
        pthread_t tc, td;
        CHECK(pthread_create(&tc, NULL, ep_caller, &ep) == 0, "create caller");
        CHECK(pthread_create(&td, NULL, ep_deleter, &ep) == 0, "create deleter");
        pthread_join(tc, NULL);
        pthread_join(td, NULL);

        uint64_t runs = atomic_load_explicit(&c->runs, memory_order_acquire);
        if (runs == 0) called_zero++;
        else if (runs == 1) called_once++;
        else { double_exec++; RECORD_FAIL("episode %d id=%llu runs=%llu", i,
                                          (unsigned long long)id,
                                          (unsigned long long)runs); }

        if (ep.rm1_rc == CBS_OK) rm_ok++;
        else RECORD_FAIL("episode %d first remove rc=%d", i, ep.rm1_rc);
        if (ep.rm2_rc == CBS_E_NOTFOUND) rm_second_fail++;
        else RECORD_FAIL("episode %d second remove rc=%d", i, ep.rm2_rc);
        if (ep.call_rc == CBS_E_NOTFOUND) call_notfound++;
        else if (ep.call_rc != CBS_OK)
            RECORD_FAIL("episode %d call rc=%d", i, ep.call_rc);

        /* 调用线程已 join，快照引用已释放；回收这一条（队列里只有它
         * 属于本回合，但批量回收可能带走别的已删条目——本驱动串行
         * 回合，队列中至多本条）。 */
        cbs_reap(r, 0);

        if ((i + 1) % 1000 == 0)
            printf("  episodes %d/%d double=%llu failures=%d\n", i + 1, n,
                   (unsigned long long)double_exec, failures_total());
    }

    /* 兜底回收全部 */
    for (;;) if (cbs_reap(r, 65536) == 0) break;
    cbs_destroy(r);

    uint64_t dtms = (cbs_now_ns() - t0) / 1000000;
    printf("DELETE10K_RESULT n=%d called_once=%llu called_zero=%llu "
           "double_exec=%llu rm_ok=%llu rm_second_fail=%llu "
           "call_notfound=%llu elapsed_ms=%llu failures=%d\n",
           n, (unsigned long long)called_once,
           (unsigned long long)called_zero,
           (unsigned long long)double_exec,
           (unsigned long long)rm_ok, (unsigned long long)rm_second_fail,
           (unsigned long long)call_notfound,
           (unsigned long long)dtms, failures_total());
    int ok = double_exec == 0 && rm_ok == (uint64_t)n &&
             rm_second_fail == (uint64_t)n && failures_total() == 0;
    printf("DELETE10K_%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

/* ---------------- dblrace ---------------- */

typedef struct { cbs_reg *r; uint64_t id; int rc; } dr_arg_t;
static void *dr_worker(void *arg) {
    dr_arg_t *a = arg;
    a->rc = cbs_remove(a->r, a->id);
    return NULL;
}

static int run_dblrace(int n) {
    printf("== stress dblrace: N=%d concurrent double deletes ==\n", n);
    cbs_reg *r = cbs_new((size_t)n);
    uint64_t exactly_one = 0, bad = 0;
    for (int i = 0; i < n; i++) {
        st_ctx_t *c = calloc(1, sizeof(*c));
        c->magic = STRESS_MAGIC;
        uint64_t id = 0;
        CHECK(cbs_add(r, st_cb, c, st_dtor, &id) == CBS_OK, "add");
        dr_arg_t a1 = {r, id, 999}, a2 = {r, id, 999};
        pthread_t t1, t2;
        pthread_create(&t1, NULL, dr_worker, &a1);
        pthread_create(&t2, NULL, dr_worker, &a2);
        pthread_join(t1, NULL);
        pthread_join(t2, NULL);
        int oks = (a1.rc == CBS_OK) + (a2.rc == CBS_OK);
        int nf  = (a1.rc == CBS_E_NOTFOUND) + (a2.rc == CBS_E_NOTFOUND);
        if (oks == 1 && nf == 1) exactly_one++;
        else { bad++; RECORD_FAIL("dblrace i=%d rcs=%d,%d", i, a1.rc, a2.rc); }
        cbs_reap(r, 0);
    }
    for (;;) if (cbs_reap(r, 65536) == 0) break;
    cbs_destroy(r);
    printf("DBLRACE_RESULT n=%d exactly_one_winner=%llu bad=%llu failures=%d\n",
           n, (unsigned long long)exactly_one, (unsigned long long)bad,
           failures_total());
    int ok = bad == 0 && exactly_one == (uint64_t)n && failures_total() == 0;
    printf("DBLRACE_%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

/* ---------------- emit-storm（定时轮次） ---------------- */

typedef struct {
    cbs_reg *r;
    _Atomic int stop;
    _Atomic uint64_t rounds;
    int work;
} storm_env_t;

static void *emitter_thread(void *arg) {
    storm_env_t *e = arg;
    while (!atomic_load_explicit(&e->stop, memory_order_acquire)) {
        size_t k = cbs_emit(e->r, 909);
        atomic_fetch_add_explicit(&e->rounds, 1, memory_order_relaxed);
        (void)k;
    }
    /* 停止标志置位时可能正有一轮 emit 在途；再补一次空转确保看到。 */
    return NULL;
}

typedef struct {
    cbs_reg *r;
    uint64_t *ids;
    int lo, hi;
} deleter_arg_t;

static void *deleter_thread(void *arg) {
    deleter_arg_t *a = arg;
    for (int i = a->lo; i < a->hi; i++) {
        int rc = cbs_remove(a->r, a->ids[i]);
        if (rc != CBS_OK) RECORD_FAIL("storm remove[%d] rc=%d", i, rc);
    }
    return NULL;
}

static int run_emit_storm(double seconds, int E, int D, int N) {
    printf("== stress emit-storm: %.1fs emitters=%d deleters=%d scale=%d ==\n",
           seconds, E, D, N);
    atomic_store(&g_corrupt, 0);
    uint64_t deadline = cbs_now_ns() + (uint64_t)(seconds * 1e9);
    uint64_t cycles = 0, total_removed = 0, total_rounds = 0, total_runs = 0;
    int rc_all = 0;

    while (cbs_now_ns() < deadline) {
        cbs_reg *r = cbs_new((size_t)N);
        uint64_t *ids = malloc((size_t)N * sizeof(*ids));
        st_ctx_t **cs = calloc((size_t)N, sizeof(*cs));
        CHECK(r && ids && cs, "storm oom");
        for (int i = 0; i < N; i++) {
            cs[i] = calloc(1, sizeof(*cs[i]));
            cs[i]->magic = STRESS_MAGIC;
            cs[i]->work = 4;
            CHECK(cbs_add(r, st_cb, cs[i], st_dtor, &ids[i]) == CBS_OK,
                  "storm add %d", i);
        }

        storm_env_t env = {r, 0, 0, 4};
        pthread_t et[64], dt[64];
        CHECK(E <= 64 && D <= 64, "thread caps");
        for (int i = 0; i < E; i++)
            pthread_create(&et[i], NULL, emitter_thread, &env);

        deleter_arg_t da[64];
        int base = 0;
        for (int d = 0; d < D; d++) {
            int lo = base;
            int hi = (int)((uint64_t)(d + 1) * N / D);
            base = hi;
            da[d].r = r; da[d].ids = ids; da[d].lo = lo; da[d].hi = hi;
            pthread_create(&dt[d], NULL, deleter_thread, &da[d]);
        }
        for (int d = 0; d < D; d++) pthread_join(dt[d], NULL);

        atomic_store_explicit(&env.stop, 1, memory_order_release);
        for (int i = 0; i < E; i++) pthread_join(et[i], NULL);

        CHECK(cbs_drain(r, 10ull * 1000000000ull) == CBS_OK, "storm drain timeout");
        CHECK(cbs_started_count(r) == cbs_done_count(r),
              "storm started=%llu done=%llu mismatch",
              (unsigned long long)cbs_started_count(r),
              (unsigned long long)cbs_done_count(r));
        CHECK(cbs_inflight_count(r) == 0, "storm inflight=%llu",
              (unsigned long long)cbs_inflight_count(r));

        /* 汇总调用次数必须在 reap 之前：reap 的 dtor 会释放每个 ctx。 */
        for (int i = 0; i < N; i++)
            total_runs += atomic_load_explicit(&cs[i]->runs, memory_order_acquire);
        total_rounds += atomic_load(&env.rounds);
        total_removed += (uint64_t)N;
        cycles++;

        for (;;) if (cbs_reap(r, 65536) == 0) break;
        CHECK(cbs_reclaimed_count(r) == (uint64_t)N,
              "storm cycle %llu reclaimed=%llu want %d",
              (unsigned long long)cycles,
              (unsigned long long)cbs_reclaimed_count(r), N);

        cbs_destroy(r);
        free(ids);
        free(cs); /* ctx 已由 dtor 释放 */

        if (atomic_load(&g_corrupt) != 0) {
            RECORD_FAIL("corrupted context detections=%llu",
                        (unsigned long long)atomic_load(&g_corrupt));
            rc_all = 1;
            break;
        }
    }

    uint64_t corrupt = atomic_load(&g_corrupt);
    printf("STORM_RESULT seconds=%.1f cycles=%llu callbacks_registered=%llu "
           "emit_rounds=%llu total_runs=%llu corrupt=%llu failures=%d\n",
           seconds, (unsigned long long)cycles,
           (unsigned long long)total_removed,
           (unsigned long long)total_rounds,
           (unsigned long long)total_runs, (unsigned long long)corrupt,
           failures_total());
    int ok = corrupt == 0 && failures_total() == 0 && rc_all == 0;
    printf("STORM_%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

/* ---------------- lat ---------------- */

static void lat_cb(int event_id, void *ctx) { (void)event_id; (void)ctx; }

static int run_lat(int n, int trials, uint64_t gate_ns, int pin_cpu) {
    if (pin_cpu >= 0) {
        if (pin_to_cpu(pin_cpu) != 0)
            printf("LAT pin to cpu %d failed: %s\n", pin_cpu, strerror(errno));
        else
            printf("LAT pinned to cpu %d\n", pin_cpu);
    }
    printf("== latency cbs_remove: N=%d trials=%d gate p50<=%lluns ==\n",
           n, trials, (unsigned long long)gate_ns);

    /* 预热：一个小注册表上先删一轮，触发页表/缓存/分支稳定。 */
    {
        cbs_reg *w = cbs_new(64);
        uint64_t wid[64];
        for (int i = 0; i < 64; i++) cbs_add(w, lat_cb, NULL, NULL, &wid[i]);
        uint64_t ws[64];
        for (int i = 0; i < 64; i++) { uint64_t a = cbs_now_ns(); cbs_remove(w, wid[i]); ws[i] = cbs_now_ns() - a; }
        (void)lat_compute(ws, 64);
        cbs_destroy(w);
    }

    int gate_fail = 0;
    for (int t = 0; t < trials; t++) {
        cbs_reg *r = cbs_new((size_t)n);
        uint64_t *ids = malloc((size_t)n * sizeof(*ids));
        uint64_t *samp = malloc((size_t)n * sizeof(*samp));
        CHECK(r && ids && samp, "lat oom");
        for (int i = 0; i < n; i++)
            CHECK(cbs_add(r, lat_cb, NULL, NULL, &ids[i]) == CBS_OK, "lat add");

        for (int i = 0; i < n; i++) {
            uint64_t t0 = cbs_now_ns();
            int rc = cbs_remove(r, ids[i]);
            uint64_t t1 = cbs_now_ns();
            samp[i] = t1 - t0;
            if (rc != CBS_OK) RECORD_FAIL("lat remove[%d] rc=%d", i, rc);
        }
        latstat_t st = lat_compute(samp, (size_t)n);
        lat_print("remove", &st);
        printf("LATGATE trial=%d p50=%llu gate=%llu %s\n", t,
               (unsigned long long)st.p50_ns, (unsigned long long)gate_ns,
               st.p50_ns <= gate_ns ? "PASS" : "FAIL");
        if (st.p50_ns > gate_ns) gate_fail = 1;

        cbs_destroy(r);
        free(ids);
        free(samp);
    }
    printf("LAT_%s (gate median <= %llu ns)\n", gate_fail ? "FAIL" : "PASS",
           (unsigned long long)gate_ns);
    return gate_fail || failures_total() ? 1 : 0;
}

static int arg_int(int argc, char **argv, const char *key, int def) {
    for (int i = 0; i < argc - 1; i++)
        if (strcmp(argv[i], key) == 0) return atoi(argv[i + 1]);
    return def;
}

static double arg_double(int argc, char **argv, const char *key, double def) {
    for (int i = 0; i < argc - 1; i++)
        if (strcmp(argv[i], key) == 0) return atof(argv[i + 1]);
    return def;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
                "usage: %s delete10k [--scale N] [--work W] | dblrace "
                "[--scale N] | emit-storm [--seconds S] [--emitters E] "
                "[--deleters D] [--scale N] | lat [--scale N] [--trials T] "
                "[--gate-ns G] [--pin CPU]\n", argv[0]);
        return 2;
    }
    const char *mode = argv[1];
    int rc = 0;
    if (strcmp(mode, "delete10k") == 0) {
        rc = run_delete10k(arg_int(argc, argv, "--scale", 10000),
                           (unsigned)arg_int(argc, argv, "--work", 16));
    } else if (strcmp(mode, "dblrace") == 0) {
        rc = run_dblrace(arg_int(argc, argv, "--scale", 10000));
    } else if (strcmp(mode, "emit-storm") == 0) {
        rc = run_emit_storm(arg_double(argc, argv, "--seconds", 6.0),
                            arg_int(argc, argv, "--emitters", 8),
                            arg_int(argc, argv, "--deleters", 4),
                            arg_int(argc, argv, "--scale", 10000));
    } else if (strcmp(mode, "lat") == 0) {
        rc = run_lat(arg_int(argc, argv, "--scale", 10000),
                     arg_int(argc, argv, "--trials", 5),
                     (uint64_t)arg_int(argc, argv, "--gate-ns", 40),
                     arg_int(argc, argv, "--pin", -1));
    } else {
        fprintf(stderr, "unknown mode '%s'\n", mode);
        return 2;
    }
    printf("STRESS_EXIT mode=%s rc=%d failures=%d\n", mode, rc,
           failures_total());
    return rc ? 1 : 0;
}
