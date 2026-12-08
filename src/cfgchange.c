#include "cfgchange.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <sys/stat.h>
#include <errno.h>

static long long mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int init_checked_mutex(pthread_mutex_t *mu) {
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) != 0) return -1;
    /* ERRORCHECK：一旦发生同线程重入（旧缺陷模式），锁调用直接返回
     * EDEADLK 而不是把压测挂死三分钟，让契约违反在测试中立刻暴露。 */
    int rc = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    if (rc == 0) rc = pthread_mutex_init(mu, &attr);
    pthread_mutexattr_destroy(&attr);
    return rc;
}

int cfg_system_open(cfg_system_t *s, const char *dir) {
    memset(s, 0, sizeof(*s));
    snprintf(s->dir, sizeof s->dir, "%s", dir);
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;

    if (cfgdb_open(&s->db, dir) != 0) return -1;
    if (changelog_open(&s->log, dir) != 0) return -1;
    if (init_checked_mutex(&s->net_mu) != 0) return -1;
    if (init_checked_mutex(&s->store_mu) != 0) return -1;
    /* s->log.mu 由 changelog_open 以普通锁初始化。 */
    s->graph = NULL;
    return 0;
}

void cfg_system_close(cfg_system_t *s) {
    pthread_mutex_destroy(&s->store_mu);
    pthread_mutex_destroy(&s->net_mu);
    changelog_close(&s->log);
    cfgdb_close(&s->db);
}

void cfg_system_set_graph(cfg_system_t *s, lockgraph_t *g) { s->graph = g; }

/* ---- 层级锁的唯一加/解锁路径：可选地汇入运行时图记录与等待采样 ---- */

static long long sys_lock(cfg_system_t *s, int node, pthread_mutex_t *mu) {
    if (s->graph) return lg_lock(s->graph, node, mu);
    long long t0 = mono_ns();
    assert(pthread_mutex_lock(mu) == 0);
    return mono_ns() - t0;
}

static void sys_unlock(cfg_system_t *s, int node, pthread_mutex_t *mu) {
    if (s->graph) { lg_unlock(s->graph, node, mu); return; }
    assert(pthread_mutex_unlock(mu) == 0);
}

static int kind_needs_net(int kind)   { return kind == CFG_CHANGE_NET || kind == CFG_CHANGE_MIXED; }
static int kind_needs_store(int kind) { return kind == CFG_CHANGE_STORE || kind == CFG_CHANGE_MIXED; }

int cfg_change_apply_locked(cfg_system_t *s, const cfg_change_req_t *req,
                            const jval_t *net_obj, const jval_t *store_obj,
                            cfg_change_result_t *out) {
    assert(s && req && out);
    /* 契约：调用者已按 kind 持有 net_mu / store_mu。此处不再加这两把锁。 */

    if (kind_needs_net(req->kind)) {
        if (!net_obj || net_obj->type != J_OBJ || net_obj->npairs == 0) {
            snprintf(out->message, sizeof out->message, "net payload missing");
            return -1;
        }
        if (cfgdb_apply_kv(&s->db, CFG_KIND_NET, net_obj) != 0) {
            snprintf(out->message, sizeof out->message, "db net apply failed");
            return -1;
        }
        out->net_applied = 1;
    }
    if (kind_needs_store(req->kind)) {
        if (!store_obj || store_obj->type != J_OBJ || store_obj->npairs == 0) {
            snprintf(out->message, sizeof out->message, "store payload missing");
            return -1;
        }
        if (cfgdb_apply_kv(&s->db, CFG_KIND_STORE, store_obj) != 0) {
            snprintf(out->message, sizeof out->message, "db store apply failed");
            return -1;
        }
        out->store_applied = 1;
    }

    /* 变更记录落存储的变更日志。LOG 是最低层级叶子锁：
     * 边 NET/STORE -> LOG 由 sys_lock 经 lockgraph 记录。 */
    cl_record_t rec;
    memset(&rec, 0, sizeof rec);
    rec.ts_ms = cfg_now_ms();
    rec.change_id = req->request_id;
    rec.kind = req->kind;
    rec.result = 1;
    if (req->net_json && req->net_json[0])
        snprintf(rec.net_json, sizeof rec.net_json, "%s", req->net_json);
    if (req->store_json && req->store_json[0])
        snprintf(rec.store_json, sizeof rec.store_json, "%s", req->store_json);

    sys_lock(s, LG_NODE_LOG, &s->log.mu);
    long long seq = changelog_append_locked(&s->log, &rec);
    sys_unlock(s, LG_NODE_LOG, &s->log.mu);
    if (seq < 0) {
        snprintf(out->message, sizeof out->message, "changelog append failed");
        return -1;
    }
    out->log_seq = seq;
    out->request_id = req->request_id;
    snprintf(out->message, sizeof out->message,
             "applied kind=%d request=%lld log_seq=%lld",
             req->kind, (long long)req->request_id, seq);
    return 0;
}

int cfg_change_apply(cfg_system_t *s, const cfg_change_req_t *req,
                     cfg_change_result_t *out) {
    if (!s || !req || !out) return -1;
    memset(out, 0, sizeof *out);

    if (req->kind < CFG_CHANGE_NET || req->kind > CFG_CHANGE_MIXED) {
        snprintf(out->message, sizeof out->message, "bad kind=%d", req->kind);
        return -1;
    }
    int need_net = kind_needs_net(req->kind);
    int need_store = kind_needs_store(req->kind);

    /* 解析与校验在加锁之前完成，缩短临界区。 */
    jval_t *net = NULL, *store = NULL;
    if (req->net_json) {
        net = json_parse(req->net_json, strlen(req->net_json));
        if (!net) { snprintf(out->message, sizeof out->message, "bad net json"); return -1; }
    }
    if (req->store_json) {
        store = json_parse(req->store_json, strlen(req->store_json));
        if (!store) { json_free(net); snprintf(out->message, sizeof out->message, "bad store json"); return -1; }
    }
    if (need_net && (!net || net->type != J_OBJ || net->npairs == 0)) {
        json_free(net); json_free(store);
        snprintf(out->message, sizeof out->message, "net change requires non-empty JSON object");
        return -1;
    }
    if (need_store && (!store || store->type != J_OBJ || store->npairs == 0)) {
        json_free(net); json_free(store);
        snprintf(out->message, sizeof out->message, "store change requires non-empty JSON object");
        return -1;
    }

    /*
     * 唯一的层级加锁点：严格按全局顺序 NET(level1) -> STORE(level2)。
     * 混合变更同时持两把；单类变更只持对应一把。
     * 绝不出现 STORE -> NET 的获取顺序（那会与其他路径构成等待环）。
     */
    long long wait_ns = 0;
    if (need_net) wait_ns += sys_lock(s, LG_NODE_NET, &s->net_mu);
    if (need_store) wait_ns += sys_lock(s, LG_NODE_STORE, &s->store_mu);
    out->wait_ns = wait_ns;

    int rc = cfg_change_apply_locked(s, req, net, store, out);

    /* 逆序释放：先 STORE 后 NET；LOG 已在内层体内部配对释放。 */
    if (need_store) sys_unlock(s, LG_NODE_STORE, &s->store_mu);
    if (need_net) sys_unlock(s, LG_NODE_NET, &s->net_mu);

    json_free(net);
    json_free(store);
    if (rc != 0 && out->message[0] == 0)
        snprintf(out->message, sizeof out->message, "apply failed");
    return rc;
}

int cfg_change_submit(cfg_system_t *s, const cfg_change_req_t *req,
                      cfg_change_result_t *out) {
    if (!s || !req || !out) return -1;
    memset(out, 0, sizeof *out);

    /* 1) 接口提交的变更内容先落数据库（change_requests，PENDING）。 */
    long long id = cfgdb_insert_request(&s->db, req->kind, req->net_json, req->store_json);
    if (id < 0) {
        snprintf(out->message, sizeof out->message, "insert change_request failed");
        return -1;
    }

    /* 2) 变更内容从数据库读回——实际执行以库中内容为准。 */
    cfg_request_row_t row;
    if (cfgdb_get_request(&s->db, id, &row) != 0) {
        snprintf(out->message, sizeof out->message, "read back request %lld failed", id);
        cfgdb_mark_request(&s->db, id, "FAILED");
        return -1;
    }

    cfg_change_req_t loaded;
    memset(&loaded, 0, sizeof loaded);
    loaded.kind = row.kind;
    loaded.request_id = row.id;
    loaded.net_json = row.net_payload[0] ? row.net_payload : NULL;
    loaded.store_json = row.store_payload[0] ? row.store_payload : NULL;

    /* 3) 进入加锁层次执行。 */
    cfg_change_result_t r;
    int rc = cfg_change_apply(s, &loaded, &r);

    out->request_id = id;
    out->log_seq = r.log_seq;
    out->net_applied = r.net_applied;
    out->store_applied = r.store_applied;
    out->wait_ns = r.wait_ns;
    snprintf(out->message, sizeof out->message, "%s", r.message);

    cfgdb_mark_request(&s->db, id, rc == 0 ? "APPLIED" : "FAILED");
    return rc;
}

int cfg_change_process_pending(cfg_system_t *s, long long request_id,
                               cfg_change_result_t *out) {
    if (!s || !out) return -1;
    memset(out, 0, sizeof *out);

    cfg_request_row_t row;
    if (cfgdb_get_request(&s->db, request_id, &row) != 0) {
        snprintf(out->message, sizeof out->message, "request %lld not found", request_id);
        return -1;
    }

    cfg_change_req_t req;
    memset(&req, 0, sizeof req);
    req.kind = row.kind;
    req.request_id = row.id;
    req.net_json = row.net_payload[0] ? row.net_payload : NULL;
    req.store_json = row.store_payload[0] ? row.store_payload : NULL;

    int rc = cfg_change_apply(s, &req, out);
    cfgdb_mark_request(&s->db, request_id, rc == 0 ? "APPLIED" : "FAILED");
    return rc;
}
