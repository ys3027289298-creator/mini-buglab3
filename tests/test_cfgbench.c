#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <sys/stat.h>

#include "cfgchange.h"
#include "lockgraph.h"
#include "cfgdb.h"
#include "changelog.h"

/*
 * 验收测量驱动：四份数据【分开量】，每个子命令是独立进程、独立数据集文件：
 *   test_cfgbench mixed    -> artifacts/measure/01_mixed_change.json
 *   test_cfgbench graph    -> artifacts/measure/02_lock_hierarchy.json (+.dot/.txt)
 *   test_cfgbench wait     -> artifacts/measure/03_concurrent_wait.json  (+raw csv)
 *   test_cfgbench latency  -> artifacts/measure/04_single_change_latency.json (+csv)
 * 无参数时跑小规模 smoke（写 stdout，不写 artifacts），供 `make run` 使用。
 *
 * 阈值（题目硬性要求）：并发下任意线程在层级锁上的最大等待 <= 200 ms；
 * 单次变更 P99 <= 40 ms。
 */

#define LIMIT_WAIT_MS 200.0
#define LIMIT_P99_MS  40.0

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static long env_long(const char *name, long def) {
    const char *e = getenv(name);
    return e && *e ? atol(e) : def;
}

static void reset_runtime_dir(const char *dir) {
    char cmd[800];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p runtime artifacts/measure", dir);
    if (system(cmd) != 0) { /* 忽略 */ }
}

static void iso_now(char *out, size_t n) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, n, "%Y-%m-%dT%H:%M:%S%z", &tm);
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double percentile_sorted(const double *s, size_t n, double q) {
    if (n == 0) return 0;
    size_t idx = (size_t)(q * (double)(n - 1) + 0.5);
    if (idx >= n) idx = n - 1;
    return s[idx];
}

static void register_nodes(lockgraph_t *g) {
    lg_init(g, LG_NODE_SYS_COUNT);
    lg_node(g, LG_NODE_NET,   "NET",   1, "网络配置变更锁 net_mu");
    lg_node(g, LG_NODE_STORE,  "STORE", 2, "存储配置变更锁 store_mu");
    lg_node(g, LG_NODE_LOG,    "LOG",   3, "变更日志存储锁 change.log.mu");
}

/* ---------------- 数据集 01：混合变更走完检查 ---------------- */

struct step { const char *name; int ok; char detail[512]; };

static int cmd_mixed(const char *outdir) {
    const char *dir = "runtime/bench-mixed";
    reset_runtime_dir(dir);
    cfg_system_t sys;
    if (cfg_system_open(&sys, dir) != 0) { printf("mixed: open failed\n"); return 1; }

    struct step steps[8];
    int nstep = 0;
    int total_checks = 0, passed = 0;
    #define RECORD(cond, label, fmt, ...) do { \
        struct step *st = &steps[nstep++]; \
        st->name = label; st->ok = (cond) ? 1 : 0; \
        snprintf(st->detail, sizeof st->detail, fmt, ##__VA_ARGS__); \
        total_checks++; if (cond) passed++; \
        printf("mixed: [%s] %s %s\n", (cond) ? "ok" : "FAIL", label, st->detail); \
    } while (0)

    cfg_change_result_t r;
    cfg_change_req_t req;

    memset(&req, 0, sizeof req);
    req.kind = CFG_CHANGE_NET;
    req.net_json = "{\"listen_port\":\"9090\",\"max_conn\":\"2048\"}";
    memset(&r, 0, sizeof r);
    int rc = cfg_change_submit(&sys, &req, &r);
    RECORD(rc == 0 && r.net_applied == 1, "net_change_via_api_path",
           "rc=%d id=%lld seq=%lld", rc, (long long)r.request_id, (long long)r.log_seq);

    memset(&req, 0, sizeof req);
    req.kind = CFG_CHANGE_STORE;
    req.store_json = "{\"cache_mb\":\"512\"}";
    memset(&r, 0, sizeof r);
    rc = cfg_change_submit(&sys, &req, &r);
    RECORD(rc == 0 && r.store_applied == 1, "store_change_via_api_path",
           "rc=%d id=%lld seq=%lld", rc, (long long)r.request_id, (long long)r.log_seq);

    /* 关键：同时改两种配置的混合变更必须走完 */
    memset(&req, 0, sizeof req);
    req.kind = CFG_CHANGE_MIXED;
    req.net_json = "{\"bind_addr\":\"0.0.0.0\",\"listen_port\":\"18443\"}";
    req.store_json = "{\"data_dir\":\"/data/mixed\",\"cache_mb\":\"1024\",\"fsync\":\"1\"}";
    memset(&r, 0, sizeof r);
    double t0 = now_ms();
    rc = cfg_change_submit(&sys, &req, &r);
    double dt = now_ms() - t0;
    RECORD(rc == 0 && r.net_applied == 1 && r.store_applied == 1,
           "mixed_change_both_kinds_completes",
           "rc=%d id=%lld seq=%lld latency=%.3fms %s",
           rc, (long long)r.request_id, (long long)r.log_seq, dt, r.message);

    char cfg[16384];
    int ok_net = cfgdb_config_object_json(&sys.db, CFG_KIND_NET, cfg, sizeof cfg) == 0
                 && strstr(cfg, "18443") && strstr(cfg, "0.0.0.0");
    RECORD(ok_net, "mixed_net_values_in_database",
           "config_net contains listen_port=18443 and bind_addr=0.0.0.0");
    int ok_store = cfgdb_config_object_json(&sys.db, CFG_KIND_STORE, cfg, sizeof cfg) == 0
                   && strstr(cfg, "/data/mixed") && strstr(cfg, "1024");
    RECORD(ok_store, "mixed_store_values_in_database",
           "config_store contains data_dir=/data/mixed and cache_mb=1024");

    cl_record_t recs[32];
    int nr = changelog_read_all(&sys.log, recs, 32);
    int log_ok = nr >= 3 && recs[2].kind == CFG_CHANGE_MIXED
                 && strstr(recs[2].net_json, "18443")
                 && strstr(recs[2].store_json, "/data/mixed");
    RECORD(log_ok, "mixed_record_in_storage_changelog",
           "records=%d last_kind=%d seq=%lld", nr, nr >= 3 ? recs[2].kind : -1,
           nr >= 3 ? recs[2].seq : -1);

    /* 数据库队列路径：内容直接从 change_requests 读 */
    long long qid = cfgdb_insert_request(&sys.db, CFG_CHANGE_MIXED,
        "{\"listen_port\":\"9999\"}", "{\"cache_mb\":\"2048\"}");
    memset(&r, 0, sizeof r);
    rc = cfg_change_process_pending(&sys, qid, &r);
    RECORD(qid > 0 && rc == 0 && r.net_applied && r.store_applied,
           "mixed_change_read_from_database_queue",
           "qid=%lld rc=%d seq=%lld", qid, rc, (long long)r.log_seq);

    int all_pass = (passed == total_checks);

    if (outdir) {
        char path[700], stamp[40];
        iso_now(stamp, sizeof stamp);
        snprintf(path, sizeof path, "%s/01_mixed_change.json", outdir);
        FILE *f = fopen(path, "w");
        if (f) {
            fprintf(f, "{\n");
            fprintf(f, "  \"dataset\": \"01_mixed_change_walkthrough\",\n");
            fprintf(f, "  \"generated_at\": \"%s\",\n", stamp);
            fprintf(f, "  \"scenario\": \"one change modifying BOTH net and store configs\",\n");
            fprintf(f, "  \"checks_total\": %d,\n", total_checks);
            fprintf(f, "  \"checks_passed\": %d,\n", passed);
            fprintf(f, "  \"all_pass\": %s,\n", all_pass ? "true" : "false");
            fprintf(f, "  \"steps\": [\n");
            for (int i = 0; i < nstep; i++) {
                fprintf(f, "    {\"name\":");
                /* name/detail 受控，简单转义 */
                fprintf(f, "\"");
                for (const char *p = steps[i].name; *p; p++) fputc(*p == '"' ? '\'' : *p, f);
                fprintf(f, "\",\"ok\":%s,\"detail\":\"", steps[i].ok ? "true" : "false");
                for (const char *p = steps[i].detail; *p; p++) {
                    if (*p == '"' || *p == '\\') fputc('\\', f);
                    fputc(*p, f);
                }
                fprintf(f, "\"}%s\n", i + 1 < nstep ? "," : "");
            }
            fprintf(f, "  ]\n}\n");
            fclose(f);
            printf("mixed: wrote %s (%d/%d checks pass)\n", path, passed, total_checks);
        }
    }
    cfg_system_close(&sys);
    return all_pass ? 0 : 1;
    #undef RECORD
}

/* ---------------- 数据集 02：层级图成环检查 ---------------- */

static int cmd_graph(const char *outdir) {
    const char *dir = "runtime/bench-graph";
    reset_runtime_dir(dir);
    cfg_system_t sys;
    if (cfg_system_open(&sys, dir) != 0) { printf("graph: open failed\n"); return 1; }

    lockgraph_t g;
    register_nodes(&g);
    cfg_system_set_graph(&sys, &g);

    /* 跑一组覆盖三种路径的变更，让运行时图记录真实边。 */
    int changes = 0;
    cfg_change_result_t r;
    for (int i = 0; i < 48; i++) {
        cfg_change_req_t req;
        memset(&req, 0, sizeof req);
        memset(&r, 0, sizeof r);
        char nb[128], sb[128];
        if (i % 3 == 0) {
            req.kind = CFG_CHANGE_NET;
            snprintf(nb, sizeof nb, "{\"listen_port\":\"%d\"}", 8000 + i);
            req.net_json = nb;
        } else if (i % 3 == 1) {
            req.kind = CFG_CHANGE_STORE;
            snprintf(sb, sizeof sb, "{\"cache_mb\":\"%d\"}", 64 + i);
            req.store_json = sb;
        } else {
            req.kind = CFG_CHANGE_MIXED;
            snprintf(nb, sizeof nb, "{\"listen_port\":\"%d\"}", 9000 + i);
            snprintf(sb, sizeof sb, "{\"cache_mb\":\"%d\"}", 128 + i);
            req.net_json = nb; req.store_json = sb;
        }
        if (cfg_change_submit(&sys, &req, &r) != 0) {
            printf("graph: workload change %d failed: %s\n", i, r.message);
            cfg_system_set_graph(&sys, NULL);
            lg_destroy(&g); cfg_system_close(&sys);
            return 1;
        }
        changes++;
    }

    char cycle[256] = {0};
    int cycle_found = lg_find_cycle(&g, cycle, sizeof cycle);
    int acyclic = !cycle_found;
    printf("graph: changes=%d cycle_found=%d %s\n", changes, cycle_found,
           cycle_found ? cycle : "(DAG)");
    for (int u = 0; u < g.n_nodes; u++)
        for (int v = 0; v < g.n_nodes; v++)
            if (g.edge_count[u][v])
                printf("graph: edge %s(L%d) -> %s(L%d) count=%lld\n",
                       g.name[u], g.level[u], g.name[v], g.level[v], g.edge_count[u][v]);

    if (outdir) {
        char path[700], stamp[40], dot[700], txt[700];
        iso_now(stamp, sizeof stamp);
        snprintf(path, sizeof path, "%s/02_lock_hierarchy.json", outdir);
        snprintf(dot, sizeof dot, "%s/lock_hierarchy.dot", outdir);
        snprintf(txt, sizeof txt, "%s/lock_hierarchy.txt", outdir);
        lg_write_dot(&g, dot);
        lg_write_text(&g, txt);

        FILE *f = fopen(path, "w");
        if (f) {
            fprintf(f, "{\n");
            fprintf(f, "  \"dataset\": \"02_lock_hierarchy_cycle_check\",\n");
            fprintf(f, "  \"generated_at\": \"%s\",\n", stamp);
            fprintf(f, "  \"method\": \"runtime edge recording under instrumented locks + DFS three-color cycle detection\",\n");
            fprintf(f, "  \"workload_changes\": %d,\n", changes);
            fprintf(f, "  \"declared_order\": [\"NET(level1)\",\"STORE(level2)\",\"LOG(level3)\"],\n");
            fprintf(f, "  \"diagram_dot\": \"lock_hierarchy.dot\",\n");
            fprintf(f, "  \"diagram_text\": \"lock_hierarchy.txt\",\n");
            fprintf(f, "  \"nodes\": [\n");
            for (int i = 0; i < g.n_nodes; i++)
                fprintf(f, "    {\"id\":%d,\"name\":\"%s\",\"level\":%d,\"protects\":\"%s\",\"acquires\":%lld}%s\n",
                        i, g.name[i], g.level[i], g.protects[i], g.acquire_count[i],
                        i + 1 < g.n_nodes ? "," : "");
            fprintf(f, "  ],\n  \"edges\": [\n");
            int first = 1;
            for (int u = 0; u < g.n_nodes; u++)
                for (int v = 0; v < g.n_nodes; v++)
                    if (g.edge_count[u][v]) {
                        if (!first) fputs(",\n", f);
                        first = 0;
                        fprintf(f, "    {\"from\":\"%s\",\"to\":\"%s\",\"from_level\":%d,\"to_level\":%d,\"count\":%lld}",
                                g.name[u], g.name[v], g.level[u], g.level[v], g.edge_count[u][v]);
                    }
            fprintf(f, "\n  ],\n");
            fprintf(f, "  \"cycle_found\": %s,\n", cycle_found ? "true" : "false");
            fputs("  \"cycle_path\": ", f);
            if (cycle_found) {
                fputc('"', f);
                for (char *p = cycle; *p; p++) { if (*p == '"' || *p == '\\') fputc('\\', f); fputc(*p, f); }
                fputs("\"", f);
            } else {
                fputs("null", f);
            }
            fprintf(f, ",\n  \"acyclic\": %s,\n", acyclic ? "true" : "false");
            fprintf(f, "  \"verdict\": \"%s\"\n}\n", acyclic ? "PASS" : "FAIL_CYCLE");
            fclose(f);
            printf("graph: wrote %s and lock_hierarchy.{dot,txt}\n", path);
        }
    }

    cfg_system_set_graph(&sys, NULL);
    lg_destroy(&g);
    cfg_system_close(&sys);
    return acyclic ? 0 : 1;
}

/* ---------------- 数据集 03：并发变更等待时长 ---------------- */

struct wait_worker {
    pthread_t th;
    int id;
    int iters;
    cfg_system_t *sys;
    lockgraph_t *g;
    pthread_barrier_t *bar;
    double thread_max_ms;
    long long changes_ok;
};

static void *wait_worker_main(void *arg) {
    struct wait_worker *w = arg;
    pthread_barrier_wait(w->bar);
    char nb[160], sb[160];
    for (int i = 0; i < w->iters; i++) {
        cfg_change_req_t req;
        memset(&req, 0, sizeof req);
        int pick = i % 10;
        if (pick < 4) {
            req.kind = CFG_CHANGE_NET;
            snprintf(nb, sizeof nb, "{\"listen_port\":\"%d\",\"max_conn\":\"%d\"}",
                     10000 + w->id * 1000 + i, 100 + i);
            req.net_json = nb;
        } else if (pick < 7) {
            req.kind = CFG_CHANGE_STORE;
            snprintf(sb, sizeof sb, "{\"cache_mb\":\"%d\",\"data_dir\":\"/d/%d/%d\"}",
                     64 + i, w->id, i);
            req.store_json = sb;
        } else {
            req.kind = CFG_CHANGE_MIXED;
            snprintf(nb, sizeof nb, "{\"listen_port\":\"%d\"}", 20000 + w->id * 1000 + i);
            snprintf(sb, sizeof sb, "{\"cache_mb\":\"%d\"}", 128 + i);
            req.net_json = nb; req.store_json = sb;
        }
        cfg_change_result_t r;
        memset(&r, 0, sizeof r);
        if (cfg_change_submit(w->sys, &req, &r) != 0) {
            fprintf(stderr, "wait worker %d iter %d failed: %s\n", w->id, i, r.message);
            w->changes_ok = -1;
            return NULL;
        }
        w->changes_ok++;
    }
    /* 本线程在层级锁上的最大等待（样本由 lg 记录在私有 TLS）。 */
    lg_tls_t *t = lg_tls_get(w->g);
    long long mx = 0;
    for (size_t i = 0; i < t->nwait; i++) if (t->wait_ns[i] > mx) mx = t->wait_ns[i];
    w->thread_max_ms = mx / 1e6;
    return NULL;
}

static int cmd_wait(const char *outdir, int threads, int iters) {
    const char *dir = "runtime/bench-concurrent";
    reset_runtime_dir(dir);
    cfg_system_t sys;
    if (cfg_system_open(&sys, dir) != 0) { printf("wait: open failed\n"); return 1; }
    lockgraph_t g;
    register_nodes(&g);
    cfg_system_set_graph(&sys, &g);

    pthread_barrier_t bar;
    pthread_barrier_init(&bar, NULL, (unsigned)threads);
    struct wait_worker *ws = calloc((size_t)threads, sizeof(*ws));
    for (int i = 0; i < threads; i++) {
        ws[i].id = i; ws[i].iters = iters; ws[i].sys = &sys; ws[i].g = &g; ws[i].bar = &bar;
        if (pthread_create(&ws[i].th, NULL, wait_worker_main, &ws[i]) != 0) {
            printf("wait: create thread %d failed\n", i); return 1;
        }
    }
    double t0 = now_ms();
    for (int i = 0; i < threads; i++) pthread_join(ws[i].th, NULL);
    double wall_ms = now_ms() - t0;
    pthread_barrier_destroy(&bar);

    lg_wait_stats_t all;
    lg_wait_stats_all(&g, &all);
    lg_wait_stats_t per[LG_NODE_SYS_COUNT];
    for (int n = 0; n < LG_NODE_SYS_COUNT; n++) lg_wait_stats_node(&g, n, &per[n]);

    double max_ms = all.max_ns / 1e6;
    double mean_ms = all.count ? (double)all.sum_ns / all.count / 1e6 : 0;
    int any_fail = 0;
    long long total_ok = 0;
    double thread_max[256];
    for (int i = 0; i < threads && i < 256; i++) {
        thread_max[i] = ws[i].thread_max_ms;
        if (ws[i].changes_ok < 0) any_fail = 1;
        total_ok += ws[i].changes_ok;
    }
    int pass = !any_fail && max_ms <= LIMIT_WAIT_MS;

    printf("wait: threads=%d iters=%d changes=%lld wall=%.1fms\n",
           threads, iters, total_ok, wall_ms);
    printf("wait: lock-wait samples=%zu max=%.4f ms mean=%.4f ms p99=%.4f ms  LIMIT %.0f ms -> %s\n",
           all.count, max_ms, mean_ms, all.p99_ns / 1e6, LIMIT_WAIT_MS, pass ? "PASS" : "FAIL");
    for (int n = 0; n < LG_NODE_SYS_COUNT; n++)
        printf("wait:   %-6s count=%zu max=%.4f ms p99=%.4f ms\n",
               g.name[n], per[n].count, per[n].max_ns / 1e6, per[n].p99_ns / 1e6);

    if (outdir) {
        char path[700], csv[700], stamp[40];
        iso_now(stamp, sizeof stamp);
        snprintf(path, sizeof path, "%s/03_concurrent_wait.json", outdir);
        snprintf(csv, sizeof csv, "%s/03_wait_samples.csv", outdir);

        FILE *cf = fopen(csv, "w");
        if (cf) {
            fputs("thread_tls_index,node,wait_ms\n", cf);
            long ti = 0;
            for (lg_tls_t *t = g.tls_list; t; t = t->next, ti++)
                for (size_t i = 0; i < t->nwait; i++)
                    fprintf(cf, "%ld,%s,%.6f\n", ti,
                            g.name[t->wait_node[i]] ? g.name[t->wait_node[i]] : "?",
                            t->wait_ns[i] / 1e6);
            fclose(cf);
        }

        FILE *f = fopen(path, "w");
        if (f) {
            fprintf(f, "{\n");
            fprintf(f, "  \"dataset\": \"03_concurrent_change_wait\",\n");
            fprintf(f, "  \"generated_at\": \"%s\",\n", stamp);
            fprintf(f, "  \"method\": \"%d threads barrier-released, each %d mixed-pattern changes via cfg_change_submit; "
                       "per-acquisition pthread_mutex_lock blocking time instrumented by lockgraph\",\n",
                    threads, iters);
            fprintf(f, "  \"threads\": %d,\n", threads);
            fprintf(f, "  \"iters_per_thread\": %d,\n", iters);
            fprintf(f, "  \"changes_completed\": %lld,\n", total_ok);
            fprintf(f, "  \"wall_ms\": %.3f,\n", wall_ms);
            fprintf(f, "  \"limit_max_wait_ms\": %.1f,\n", LIMIT_WAIT_MS);
            fprintf(f, "  \"pass\": %s,\n", pass ? "true" : "false");
            fprintf(f, "  \"wait_all\": {\"samples\": %zu, \"max_ms\": %.6f, \"mean_ms\": %.6f, "
                       "\"p50_ms\": %.6f, \"p95_ms\": %.6f, \"p99_ms\": %.6f},\n",
                    all.count, max_ms, mean_ms, all.p50_ns / 1e6,
                    all.p95_ns / 1e6, all.p99_ns / 1e6);
            fprintf(f, "  \"wait_by_node\": {\n");
            for (int n = 0; n < LG_NODE_SYS_COUNT; n++) {
                fprintf(f, "    \"%s\": {\"samples\": %zu, \"max_ms\": %.6f, \"mean_ms\": %.6f, \"p99_ms\": %.6f}%s\n",
                        g.name[n], per[n].count, per[n].max_ns / 1e6,
                        per[n].count ? (double)per[n].sum_ns / per[n].count / 1e6 : 0.0,
                        per[n].p99_ns / 1e6, n + 1 < LG_NODE_SYS_COUNT ? "," : "");
            }
            fprintf(f, "  },\n");
            fprintf(f, "  \"thread_max_wait_ms\": [");
            for (int i = 0; i < threads && i < 256; i++)
                fprintf(f, "%s%.6f", i ? "," : "", thread_max[i]);
            fprintf(f, "]\n}\n");
            fclose(f);
            printf("wait: wrote %s (+ csv)\n", path);
        }
    }

    cfg_system_set_graph(&sys, NULL);
    lg_destroy(&g);
    free(ws);
    cfg_system_close(&sys);
    return pass ? 0 : 1;
}

/* ---------------- 数据集 04：单次变更分位数 ---------------- */

static int cmd_latency(const char *outdir, int n) {
    const char *dir = "runtime/bench-latency";
    reset_runtime_dir(dir);
    cfg_system_t sys;
    if (cfg_system_open(&sys, dir) != 0) { printf("latency: open failed\n"); return 1; }
    /* 纯净路径：不挂图记录器，测量前端同款 cfg_change_submit 端到端耗时。 */

    int warm = 20;
    cfg_change_result_t r;
    for (int i = 0; i < warm; i++) {
        cfg_change_req_t req; memset(&req, 0, sizeof req);
        req.kind = CFG_CHANGE_NET;
        req.net_json = "{\"listen_port\":\"8080\"}";
        memset(&r, 0, sizeof r);
        if (cfg_change_submit(&sys, &req, &r) != 0) { printf("latency warmup failed\n"); return 1; }
    }

    double *samples = malloc((size_t)n * sizeof(*samples));
    int *kinds = malloc((size_t)n * sizeof(*kinds));
    int failures = 0;
    double t_start = now_ms();
    for (int i = 0; i < n; i++) {
        cfg_change_req_t req; memset(&req, 0, sizeof req);
        char nb[128], sb[128];
        int kind = i % 3; /* 轮询 net / store / mixed，P99 覆盖最重的混合变更 */
        kinds[i] = kind + 1;
        if (kind == 0) {
            req.kind = CFG_CHANGE_NET;
            snprintf(nb, sizeof nb, "{\"listen_port\":\"%d\"}", 8000 + (i % 500));
            req.net_json = nb;
        } else if (kind == 1) {
            req.kind = CFG_CHANGE_STORE;
            snprintf(sb, sizeof sb, "{\"cache_mb\":\"%d\"}", 64 + (i % 500));
            req.store_json = sb;
        } else {
            req.kind = CFG_CHANGE_MIXED;
            snprintf(nb, sizeof nb, "{\"listen_port\":\"%d\"}", 9000 + (i % 500));
            snprintf(sb, sizeof sb, "{\"cache_mb\":\"%d\"}", 128 + (i % 500));
            req.net_json = nb; req.store_json = sb;
        }
        memset(&r, 0, sizeof r);
        double t0 = now_ms();
        int rc = cfg_change_submit(&sys, &req, &r);
        samples[i] = now_ms() - t0;
        if (rc != 0) { failures++; printf("latency sample %d failed: %s\n", i, r.message); }
    }
    double total_wall = now_ms() - t_start;

    double *sorted = malloc((size_t)n * sizeof(*sorted));
    memcpy(sorted, samples, (size_t)n * sizeof(*sorted));
    qsort(sorted, (size_t)n, sizeof(*sorted), cmp_double);
    double p50 = percentile_sorted(sorted, (size_t)n, 0.50);
    double p90 = percentile_sorted(sorted, (size_t)n, 0.90);
    double p95 = percentile_sorted(sorted, (size_t)n, 0.95);
    double p99 = percentile_sorted(sorted, (size_t)n, 0.99);
    double mx = sorted[n - 1], mn = sorted[0];
    double sum = 0; for (int i = 0; i < n; i++) sum += samples[i];
    double mean = sum / n;
    int pass = failures == 0 && p99 <= LIMIT_P99_MS;

    printf("latency: n=%d (net/store/mixed 1:1:1) wall=%.1fms failures=%d\n", n, total_wall, failures);
    printf("latency: min=%.4f p50=%.4f p90=%.4f p95=%.4f p99=%.4f max=%.4f mean=%.4f ms\n",
           mn, p50, p90, p95, p99, mx, mean);
    printf("latency: LIMIT p99 <= %.1f ms -> %s\n", LIMIT_P99_MS, pass ? "PASS" : "FAIL");

    if (outdir) {
        char path[700], csv[700], stamp[40];
        iso_now(stamp, sizeof stamp);
        snprintf(path, sizeof path, "%s/04_single_change_latency.json", outdir);
        snprintf(csv, sizeof csv, "%s/04_latency_samples.csv", outdir);
        FILE *cf = fopen(csv, "w");
        if (cf) {
            fputs("index,kind,latency_ms\n", cf);
            for (int i = 0; i < n; i++)
                fprintf(cf, "%d,%d,%.6f\n", i, kinds[i], samples[i]);
            fclose(cf);
        }
        FILE *f = fopen(path, "w");
        if (f) {
            fprintf(f, "{\n");
            fprintf(f, "  \"dataset\": \"04_single_change_latency_percentiles\",\n");
            fprintf(f, "  \"generated_at\": \"%s\",\n", stamp);
            fprintf(f, "  \"method\": \"serial cfg_change_submit end-to-end (db insert+readback+locked apply+changelog fsync+mark), CLOCK_MONOTONIC around each call\",\n");
            fprintf(f, "  \"samples\": %d,\n", n);
            fprintf(f, "  \"warmup\": %d,\n", warm);
            fprintf(f, "  \"kind_mix\": \"net/store/mixed round-robin (mixed is the heaviest)\",\n");
            fprintf(f, "  \"failures\": %d,\n", failures);
            fprintf(f, "  \"limit_p99_ms\": %.1f,\n", LIMIT_P99_MS);
            fprintf(f, "  \"pass\": %s,\n", pass ? "true" : "false");
            fprintf(f, "  \"percentiles_ms\": {\"min\": %.6f, \"p50\": %.6f, \"p90\": %.6f, \"p95\": %.6f, \"p99\": %.6f, \"max\": %.6f, \"mean\": %.6f},\n",
                    mn, p50, p90, p95, p99, mx, mean);
            fprintf(f, "  \"raw_samples_csv\": \"04_latency_samples.csv\"\n}\n");
            fclose(f);
            printf("latency: wrote %s (+ csv)\n", path);
        }
    }

    free(sorted); free(samples); free(kinds);
    cfg_system_close(&sys);
    return pass ? 0 : 1;
}

/* ---------------- 入口 ---------------- */

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *outdir = getenv("MEASURE_DIR");
    if (!outdir || !*outdir) outdir = "artifacts/measure";

    if (argc >= 2) {
        const char *cmd = argv[1];
        if (strcmp(cmd, "mixed") == 0) return cmd_mixed(outdir);
        if (strcmp(cmd, "graph") == 0) return cmd_graph(outdir);
        if (strcmp(cmd, "wait") == 0)
            return cmd_wait(outdir, (int)env_long("BENCH_THREADS", 16),
                            (int)env_long("BENCH_ITERS", 100));
        if (strcmp(cmd, "latency") == 0)
            return cmd_latency(outdir, (int)env_long("BENCH_LATENCY_N", 500));
        printf("unknown subcommand: %s (expected mixed|graph|wait|latency)\n", cmd);
        return 2;
    }

    /* smoke：`make run` 时快速跑通四条测量链路，不写 artifacts。 */
    printf("cfgbench smoke:\n");
    int rc = 0;
    rc |= cmd_mixed(NULL) != 0;
    rc |= cmd_graph(NULL) != 0;
    rc |= cmd_wait(NULL, 4, 20) != 0;
    rc |= cmd_latency(NULL, 60) != 0;
    printf("cfgbench smoke: %s\n", rc ? "FAIL" : "PASS");
    return rc ? 1 : 0;
}
