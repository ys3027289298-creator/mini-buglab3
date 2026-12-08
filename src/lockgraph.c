#include "lockgraph.h"

#include "minjson.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

void lg_init(lockgraph_t *g, int n_nodes) {
    memset(g, 0, sizeof(*g));
    g->n_nodes = n_nodes > LG_MAX_NODES ? LG_MAX_NODES : n_nodes;
    assert(pthread_mutex_init(&g->guard, NULL) == 0);
    assert(pthread_key_create(&g->key, NULL) == 0); /* 不设析构：样本由驱动汇总 */
}

void lg_node(lockgraph_t *g, int id, const char *name, int level, const char *protects) {
    if (id < 0 || id >= g->n_nodes) return;
    g->name[id] = name;
    g->level[id] = level;
    g->protects[id] = protects;
}

void lg_destroy(lockgraph_t *g) {
    lg_tls_t *t = g->tls_list;
    while (t) {
        lg_tls_t *nx = t->next;
        free(t->wait_ns);
        free(t->wait_node);
        free(t);
        t = nx;
    }
    pthread_key_delete(g->key);
    pthread_mutex_destroy(&g->guard);
}

lg_tls_t *lg_tls_get(lockgraph_t *g) {
    lg_tls_t *t = pthread_getspecific(g->key);
    if (t) return t;
    t = calloc(1, sizeof(*t));
    assert(t);
    assert(pthread_setspecific(g->key, t) == 0);
    pthread_mutex_lock(&g->guard);
    t->next = g->tls_list;
    g->tls_list = t;
    pthread_mutex_unlock(&g->guard);
    return t;
}

long long lg_lock(lockgraph_t *g, int node, pthread_mutex_t *mu) {
    assert(node >= 0 && node < g->n_nodes);
    lg_tls_t *t = lg_tls_get(g);

    /* 记录持有栈 -> node 的层级边（边表由 guard 保护；持有栈是线程私有）。 */
    pthread_mutex_lock(&g->guard);
    for (int i = 0; i < t->depth; i++) {
        int h = t->held[i];
        if (h >= 0 && h < g->n_nodes) g->edge_count[h][node]++;
    }
    g->acquire_count[node]++;
    pthread_mutex_unlock(&g->guard);

    long long t0 = now_ns();
    int rc = pthread_mutex_lock(mu);
    long long dt = now_ns() - t0;
    assert(rc == 0);

    if (t->depth < LG_MAX_NODES) t->held[t->depth++] = node;

    if (t->nwait == t->cap_wait) {
        size_t nc = t->cap_wait ? t->cap_wait * 2 : 1024;
        long long *wn = realloc(t->wait_ns, nc * sizeof(*wn));
        int *nd = realloc(t->wait_node, nc * sizeof(*nd));
        assert(wn && nd);
        t->wait_ns = wn;
        t->wait_node = nd;
        t->cap_wait = nc;
    }
    t->wait_ns[t->nwait] = dt;
    t->wait_node[t->nwait] = node;
    t->nwait++;
    return dt;
}

void lg_unlock(lockgraph_t *g, int node, pthread_mutex_t *mu) {
    lg_tls_t *t = lg_tls_get(g);
    assert(t->depth > 0 && t->held[t->depth - 1] == node); /* 必须 LIFO */
    t->depth--;
    assert(pthread_mutex_unlock(mu) == 0);
    (void)g;
}

/* ---- 成环检查（DFS 三色） ---- */

static int dfs_cycle(lockgraph_t *g, int u, int *color, int *stack, int depth,
                     char *path, size_t pathsz) {
    color[u] = 1;
    stack[depth++] = u;
    for (int v = 0; v < g->n_nodes; v++) {
        if (g->edge_count[u][v] == 0) continue;
        if (color[v] == 0) {
            if (dfs_cycle(g, v, color, stack, depth, path, pathsz)) return 1;
        } else if (color[v] == 1) {
            /* 找到环：从栈中 v 的位置开始拼路径 */
            int start = 0;
            while (start < depth && stack[start] != v) start++;
            size_t off = 0;
            for (int i = start; i < depth; i++) {
                int w = stack[i];
                off += (size_t)snprintf(path + off, pathsz - off, "%s%s",
                                        g->name[w] ? g->name[w] : "?",
                                        i == depth - 1 ? "" : " -> ");
                if (off >= pathsz) break;
            }
            off += (size_t)snprintf(path + off, pathsz - off, " -> %s",
                                    g->name[v] ? g->name[v] : "?");
            return 1;
        }
    }
    color[u] = 2;
    return 0;
}

int lg_find_cycle(lockgraph_t *g, char *path, size_t pathsz) {
    int color[LG_MAX_NODES] = {0};
    int stack[LG_MAX_NODES];
    if (path && pathsz) path[0] = 0;
    for (int i = 0; i < g->n_nodes; i++) {
        if (color[i] == 0 && dfs_cycle(g, i, color, stack, 0, path, pathsz))
            return 1;
    }
    return 0;
}

/* ---- 统计 ---- */

static int cmp_ll(const void *a, const void *b) {
    long long x = *(const long long *)a, y = *(const long long *)b;
    return (x > y) - (x < y);
}

static void stats_from_sorted(long long *s, size_t n, lg_wait_stats_t *out) {
    memset(out, 0, sizeof(*out));
    out->count = n;
    if (n == 0) return;
    out->min_ns = s[0];
    out->max_ns = s[n - 1];
    long long sum = 0;
    for (size_t i = 0; i < n; i++) sum += s[i];
    out->sum_ns = sum;
    /* 最近秩百分位 */
    out->p50_ns = s[(size_t)((50.0 / 100.0) * (n - 1) + 0.5)];
    out->p95_ns = s[(size_t)((95.0 / 100.0) * (n - 1) + 0.5)];
    out->p99_ns = s[(size_t)((99.0 / 100.0) * (n - 1) + 0.5)];
    if (out->p99_ns > s[n - 1]) out->p99_ns = s[n - 1];
}

size_t lg_collect_wait_ns(lockgraph_t *g, long long **out) {
    size_t total = 0;
    for (lg_tls_t *t = g->tls_list; t; t = t->next) total += t->nwait;
    long long *all = malloc(total ? total * sizeof(*all) : 1);
    assert(all);
    size_t k = 0;
    for (lg_tls_t *t = g->tls_list; t; t = t->next)
        for (size_t i = 0; i < t->nwait; i++) all[k++] = t->wait_ns[i];
    qsort(all, total, sizeof(*all), cmp_ll);
    *out = all;
    return total;
}

void lg_wait_stats_all(lockgraph_t *g, lg_wait_stats_t *out) {
    long long *all = NULL;
    size_t n = lg_collect_wait_ns(g, &all);
    stats_from_sorted(all, n, out);
    free(all);
}

void lg_wait_stats_node(lockgraph_t *g, int node, lg_wait_stats_t *out) {
    size_t cap = 0, n = 0;
    long long *s = NULL;
    for (lg_tls_t *t = g->tls_list; t; t = t->next) {
        for (size_t i = 0; i < t->nwait; i++) {
            if (t->wait_node[i] != node) continue;
            if (n == cap) { cap = cap ? cap * 2 : 1024; s = realloc(s, cap * sizeof(*s)); assert(s); }
            s[n++] = t->wait_ns[i];
        }
    }
    qsort(s, n, sizeof(*s), cmp_ll);
    stats_from_sorted(s, n, out);
    free(s);
}

/* ---- 输出 ---- */

int lg_write_json(lockgraph_t *g, const char *path, int cycle_found, const char *cycle_path) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "{\n  \"nodes\": [\n");
    for (int i = 0; i < g->n_nodes; i++) {
        fputs("    {\"id\":", f); fprintf(f, "%d", i);
        fputs(",\"name\":", f); json_write_escaped(f, g->name[i] ? g->name[i] : "?");
        fprintf(f, ",\"level\":%d", g->level[i]);
        fputs(",\"protects\":", f); json_write_escaped(f, g->protects[i] ? g->protects[i] : "");
        fprintf(f, ",\"acquires\":%lld}%s\n", g->acquire_count[i],
                i + 1 < g->n_nodes ? "," : "");
    }
    fputs("  ],\n  \"edges\": [\n", f);
    int first = 1;
    for (int u = 0; u < g->n_nodes; u++)
        for (int v = 0; v < g->n_nodes; v++)
            if (g->edge_count[u][v] > 0) {
                if (!first) fputs(",\n", f);
                first = 0;
                fprintf(f, "    {\"from\":%d,\"from_name\":", u);
                json_write_escaped(f, g->name[u] ? g->name[u] : "?");
                fprintf(f, ",\"to\":%d,\"to_name\":", v);
                json_write_escaped(f, g->name[v] ? g->name[v] : "?");
                fprintf(f, ",\"count\":%lld}", g->edge_count[u][v]);
            }
    fputs("\n  ],\n", f);
    fprintf(f, "  \"cycle_found\":%s,\n", cycle_found ? "true" : "false");
    fputs("  \"cycle_path\":", f);
    if (cycle_found && cycle_path) json_write_escaped(f, cycle_path);
    else fputs("null", f);
    fprintf(f, ",\n  \"acyclic\":%s\n}\n", cycle_found ? "false" : "true");
    fclose(f);
    return 0;
}

int lg_write_dot(lockgraph_t *g, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs("digraph lock_hierarchy {\n", f);
    fputs("  rankdir=TB;\n  node [shape=box, style=filled, fillcolor=\"#eef3ff\", fontname=\"sans-serif\"];\n", f);
    fputs("  edge [fontname=\"sans-serif\"];\n\n", f);
    for (int i = 0; i < g->n_nodes; i++) {
        fprintf(f, "  N%d [label=\"%s\\nlevel %d\\n%s\"];\n", i,
                g->name[i] ? g->name[i] : "?", g->level[i],
                g->protects[i] ? g->protects[i] : "");
    }
    fputc('\n', f);
    for (int u = 0; u < g->n_nodes; u++)
        for (int v = 0; v < g->n_nodes; v++)
            if (g->edge_count[u][v] > 0)
                fprintf(f, "  N%d -> N%d [label=\"%lld 次\"];\n", u, v, g->edge_count[u][v]);
    fputs("}\n", f);
    fclose(f);
    return 0;
}

int lg_write_text(lockgraph_t *g, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs("锁持有层级图（运行时记录）\n", f);
    fputs("==========================\n\n", f);
    for (int lvl = 1; lvl <= LG_MAX_NODES; lvl++) {
        for (int i = 0; i < g->n_nodes; i++) {
            if (g->level[i] != lvl) continue;
            fprintf(f, "L%d  %-6s %s\n", lvl, g->name[i] ? g->name[i] : "?",
                    g->protects[i] ? g->protects[i] : "");
        }
    }
    fputs("\n合法获取边（持有 -> 再获取）:\n", f);
    int any = 0;
    for (int u = 0; u < g->n_nodes; u++)
        for (int v = 0; v < g->n_nodes; v++)
            if (g->edge_count[u][v] > 0) {
                any = 1;
                fprintf(f, "  %s -> %s   (%lld 次)\n",
                        g->name[u] ? g->name[u] : "?", g->name[v] ? g->name[v] : "?",
                        g->edge_count[u][v]);
            }
    if (!any) fputs("  (无)\n", f);
    char cycle[256] = {0};
    int cyc = lg_find_cycle(g, cycle, sizeof cycle);
    fprintf(f, "\n成环检查: %s%s\n", cyc ? "发现环 " : "无环 (DAG)",
            cyc ? cycle : "");
    fclose(f);
    return 0;
}
