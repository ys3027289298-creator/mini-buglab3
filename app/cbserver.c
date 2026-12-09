/*
 * cbserver.c —— callbackdel 的服务端事件路径演示
 *
 * 把 acceptance 验证过的 cbs_reg 接成一个最小但完整的服务：
 *   - 回调注册表在内存中（src/callbackdel.c），句柄即数据库回调表的 id；
 *   - 回调表落盘为 JSONL 操作日志（<data>/callbacks.jsonl）：
 *     add/del 逐条追加并 fsync，启动时重放，active 行用 cbs_restore
 *     按原 id 装回注册表（进程重启 id 不变）；
 *   - 事件路径：POST /api/events 入队，专用 worker 线程 cbs_emit 广播；
 *   - 回收：reaper 线程按 CB_REAP_MS 周期 cbs_reap 批量释放上下文，
 *     随后把数据库里已被库层回收的 deleted 行压缩掉（批量批处理）；
 *     POST /api/reap 可立即触发一次；
 *   - 前端：GET / 返回 web/index.html，按接口显示每个回调的状态。
 *
 * 仅依赖 libc + pthread，无外部数据库/框架。构建见 app/Makefile。
 */
#define _GNU_SOURCE
#include "callbackdel.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* ---------------- 小工具 ---------------- */

static uint64_t ms_now(void) { return cbs_now_ns() / 1000000ull; }

static void die(const char *msg) {
    fprintf(stderr, "cbserver: %s: %s\n", msg, strerror(errno));
    exit(1);
}

/* 动态字符串缓冲 */
typedef struct {
    char  *p;
    size_t len, cap;
} buf_t;

static void buf_init(buf_t *b) { b->p = NULL; b->len = b->cap = 0; }

static void buf_reserve(buf_t *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < b->len + extra + 1) nc <<= 1;
    char *np = realloc(b->p, nc);
    if (!np) die("realloc buf");
    b->p = np;
    b->cap = nc;
}

static void buf_append(buf_t *b, const char *s) {
    size_t n = strlen(s);
    buf_reserve(b, n);
    memcpy(b->p + b->len, s, n + 1);
    b->len += n;
}

static void buf_printf(buf_t *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    buf_reserve(b, (size_t)n);
    vsnprintf(b->p + b->len, (size_t)(b->cap - b->len), fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
}

/* JSON 字符串转义追加 */
static void buf_json_quote(buf_t *b, const char *s) {
    buf_append(b, "\"");
    for (const unsigned char *q = (const unsigned char *)s; *q; q++) {
        switch (*q) {
        case '"':  buf_append(b, "\\\""); break;
        case '\\': buf_append(b, "\\\\"); break;
        case '\n': buf_append(b, "\\n"); break;
        case '\r': buf_append(b, "\\r"); break;
        case '\t': buf_append(b, "\\t"); break;
        default:
            if (*q < 0x20) buf_printf(b, "\\u%04x", *q);
            else { char ch[2] = {(char)*q, 0}; buf_append(b, ch); }
        }
    }
    buf_append(b, "\"");
}

/* 从 JSON body 中取字符串键（只支持本服务自己生成的简单 JSON）。 */
static int json_get_string(const char *body, const char *key, char *out,
                           size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(body, pat);
    if (!k) return -1;
    k += strlen(pat);
    while (*k && *k != ':') k++;
    if (*k != ':') return -1;
    k++;
    while (*k && (*k == ' ' || *k == '\t')) k++;
    if (*k != '"') return -1;
    k++;
    size_t n = 0;
    while (*k && *k != '"') {
        if (*k == '\\' && k[1]) {
            k++;
            char c = *k;
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
            else if (c == 'r') c = '\r';
        }
        if (n + 1 < cap) out[n++] = *k;
        k++;
    }
    out[n] = '\0';
    return 0;
}

static long json_get_int(const char *body, const char *key, long def) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(body, pat);
    if (!k) return def;
    k += strlen(pat);
    while (*k && *k != ':') k++;
    if (*k != ':') return def;
    k++;
    while (*k && (*k == ' ' || *k == '\t')) k++;
    return strtol(k, NULL, 10);
}

/* ---------------- 回调处理器（内置，可落库为 handler 名） ---------------- */

typedef struct {
    char     label[128];
    uint64_t magic;
    _Atomic uint64_t hits;
} cb_ctx_t;

#define CB_CTX_MAGIC 0xC8B5C811C8B50001ULL

static void ctx_dtor(void *p) { free(p); }

static void h_event_log(int event_id, void *p) {
    cb_ctx_t *c = p;
    if (c->magic != CB_CTX_MAGIC) return;
    atomic_fetch_add_explicit(&c->hits, 1, memory_order_relaxed);
    (void)event_id;
}
static void h_metric_count(int event_id, void *p) { h_event_log(event_id, p); }
static void h_audit_trace(int event_id, void *p) { h_event_log(event_id, p); }

typedef struct { const char *name; cbs_fn fn; } handler_t;
static const handler_t HANDLERS[] = {
    {"event.log",    h_event_log},
    {"metric.count", h_metric_count},
    {"audit.trace",  h_audit_trace},
};
static const handler_t *find_handler(const char *name) {
    for (size_t i = 0; i < sizeof(HANDLERS) / sizeof(HANDLERS[0]); i++)
        if (strcmp(HANDLERS[i].name, name) == 0) return &HANDLERS[i];
    return NULL;
}

/* ---------------- 回调表持久化（JSONL） ---------------- */

typedef struct {
    uint64_t id;
    char     handler[32];
    char     label[128];
    int      deleted;   /* 内存行状态：0 active，1 已删除 */
    uint64_t ts;
} db_row_t;

typedef struct {
    char        path[512];
    pthread_mutex_t mu;
    FILE       *fp;
    db_row_t   *rows;
    size_t      nrows, cap;
} cbdb_t;

static void db_append_locked(cbdb_t *db, const char *line) {
    if (!db->fp) return;
    fputs(line, db->fp);
    fputc('\n', db->fp);
    fflush(db->fp);
    fsync(fileno(db->fp));
}

static void db_add_row_locked(cbdb_t *db, uint64_t id, const char *handler,
                              const char *label, uint64_t ts) {
    for (size_t i = 0; i < db->nrows; i++)
        if (db->rows[i].id == id) {
            snprintf(db->rows[i].handler, sizeof(db->rows[i].handler), "%s",
                     handler);
            snprintf(db->rows[i].label, sizeof(db->rows[i].label), "%s", label);
            db->rows[i].deleted = 0;
            db->rows[i].ts = ts;
            return;
        }
    if (db->nrows == db->cap) {
        size_t nc = db->cap ? db->cap * 2 : 256;
        db_row_t *nr = realloc(db->rows, nc * sizeof(*nr));
        if (!nr) die("db rows realloc");
        db->rows = nr;
        db->cap = nc;
    }
    db_row_t *r = &db->rows[db->nrows++];
    memset(r, 0, sizeof(*r));
    r->id = id;
    snprintf(r->handler, sizeof(r->handler), "%s", handler);
    snprintf(r->label, sizeof(r->label), "%s", label);
    r->ts = ts;
}

static db_row_t *db_find_locked(cbdb_t *db, uint64_t id) {
    for (size_t i = 0; i < db->nrows; i++)
        if (db->rows[i].id == id) return &db->rows[i];
    return NULL;
}

/* 重放一行 JSONL 操作。返回 0 成功。 */
static void db_replay_line(cbdb_t *db, const char *line, cbs_reg *reg) {
    char op[16] = {0};
    json_get_string(line, "op", op, sizeof(op));
    uint64_t id = (uint64_t)json_get_int(line, "id", 0);
    uint64_t ts = (uint64_t)json_get_int(line, "ts", 0);
    if (strcmp(op, "add") == 0 && id != 0) {
        char handler[32] = {0}, label[128] = {0};
        json_get_string(line, "handler", handler, sizeof(handler));
        json_get_string(line, "label", label, sizeof(label));
        const handler_t *h = find_handler(handler);
        db_add_row_locked(db, id, handler, label, ts);
        db_row_t *row = db_find_locked(db, id);
        row->deleted = 0;
        if (h) {
            cb_ctx_t *cx = calloc(1, sizeof(*cx));
            if (!cx) die("ctx calloc");
            cx->magic = CB_CTX_MAGIC;
            snprintf(cx->label, sizeof(cx->label), "%s", label);
            atomic_init(&cx->hits, 0);
            int rc = cbs_restore(reg, id, h->fn, cx, ctx_dtor);
            if (rc != CBS_OK) {
                /* 句柄冲突（理论上不会）：保留 DB 行但不挂注册表。 */
                fprintf(stderr, "cbserver: restore id=%llu rc=%d\n",
                        (unsigned long long)id, rc);
                free(cx);
            }
        }
    } else if (strcmp(op, "del") == 0 && id != 0) {
        db_row_t *r = db_find_locked(db, id);
        if (r) r->deleted = 1;
    }
}

static int db_open(cbdb_t *db, const char *data_dir, cbs_reg *reg) {
    mkdir(data_dir, 0755);
    snprintf(db->path, sizeof(db->path), "%s/callbacks.jsonl", data_dir);
    pthread_mutex_init(&db->mu, NULL);
    db->rows = NULL;
    db->nrows = db->cap = 0;

    FILE *rf = fopen(db->path, "r");
    if (rf) {
        char *line = NULL;
        size_t cap = 0;
        ssize_t n;
        while ((n = getline(&line, &cap, rf)) >= 0) {
            if (n > 1 && line[0] != '\n') db_replay_line(db, line, reg);
        }
        free(line);
        fclose(rf);
    }
    db->fp = fopen(db->path, "a");
    if (!db->fp) return -1;
    return 0;
}

/* 压缩：把仍需保留的行（active，或库层尚未回收的 deleted）重写成
 * 快照文件并原子替换，然后重开追加句柄。调用方持有 db->mu。 */
static void db_compact_locked(cbdb_t *db, cbs_reg *reg) {
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", db->path, (int)getpid());
    FILE *tf = fopen(tmp, "w");
    if (!tf) return;
    size_t kept = 0;
    for (size_t i = 0; i < db->nrows; i++) {
        db_row_t *r = &db->rows[i];
        if (r->deleted) {
            int st = CBS_ST_RECLAIMED;
            if (cbs_status(reg, r->id, &st, NULL) == CBS_OK &&
                st == CBS_ST_DELETED) {
                /* 库内条目还在等在飞回收，保留墓碑行。 */
            } else {
                continue; /* 已回收或查不到：压缩掉 */
            }
        }
        buf_t b;
        buf_init(&b);
        buf_printf(&b, "{\"op\":\"add\",\"id\":%llu,\"handler\":",
                   (unsigned long long)r->id);
        buf_json_quote(&b, r->handler);
        buf_append(&b, ",\"label\":");
        buf_json_quote(&b, r->label);
        buf_printf(&b, ",\"ts\":%llu}\n", (unsigned long long)r->ts);
        fputs(b.p, tf);
        free(b.p);
        kept++;
    }
    if (fflush(tf) != 0 || fsync(fileno(tf)) != 0) { fclose(tf); unlink(tmp); return; }
    if (fclose(tf) != 0) { unlink(tmp); return; }
    if (rename(tmp, db->path) != 0) { unlink(tmp); return; }

    fclose(db->fp);
    db->fp = fopen(db->path, "a");
    /* 内存行表同步：删掉被压缩掉的 deleted 行。 */
    size_t w = 0;
    for (size_t i = 0; i < db->nrows; i++) {
        db_row_t r = db->rows[i];
        if (r.deleted) {
            int st = CBS_ST_RECLAIMED;
            if (!(cbs_status(reg, r.id, &st, NULL) == CBS_OK &&
                  st == CBS_ST_DELETED))
                continue;
        }
        db->rows[w++] = r;
    }
    db->nrows = w;
    (void)kept;
}

/* ---------------- 事件队列与后台线程 ---------------- */

typedef struct {
    int             *items;
    size_t           n, cap;
    pthread_mutex_t  mu;
    pthread_cond_t   cv;
    _Atomic int      stop;
    cbs_reg         *reg;
    _Atomic uint64_t processed;
} eventq_t;

static void eq_init(eventq_t *q, cbs_reg *reg) {
    memset(q, 0, sizeof(*q));
    q->reg = reg;
    pthread_mutex_init(&q->mu, NULL);
    pthread_cond_init(&q->cv, NULL);
    atomic_init(&q->stop, 0);
    atomic_init(&q->processed, 0);
}

static void eq_push(eventq_t *q, int ev) {
    pthread_mutex_lock(&q->mu);
    if (q->n == q->cap) {
        size_t nc = q->cap ? q->cap * 2 : 64;
        int *ni = realloc(q->items, nc * sizeof(*ni));
        if (ni) { q->items = ni; q->cap = nc; }
    }
    if (q->n < q->cap) q->items[q->n++] = ev;
    pthread_cond_signal(&q->cv);
    pthread_mutex_unlock(&q->mu);
}

static void *event_worker(void *arg) {
    eventq_t *q = arg;
    for (;;) {
        pthread_mutex_lock(&q->mu);
        while (q->n == 0 && !atomic_load(&q->stop))
            pthread_cond_wait(&q->cv, &q->mu);
        if (q->n == 0 && atomic_load(&q->stop)) {
            pthread_mutex_unlock(&q->mu);
            break;
        }
        int ev = q->items[0];
        memmove(q->items, q->items + 1, (q->n - 1) * sizeof(*q->items));
        q->n--;
        pthread_mutex_unlock(&q->mu);

        cbs_emit(q->reg, ev);
        atomic_fetch_add_explicit(&q->processed, 1, memory_order_relaxed);
    }
    return NULL;
}

typedef struct {
    cbs_reg *reg;
    cbdb_t  *db;
    unsigned interval_ms;
    _Atomic int stop;
} reaper_t;

static void *reaper_main(void *arg) {
    reaper_t *rp = arg;
    while (!atomic_load(&rp->stop)) {
        /* 切成 50ms 小段睡眠，关闭时最多 50ms 内退出。 */
        unsigned slept = 0;
        while (slept < rp->interval_ms && !atomic_load(&rp->stop)) {
            unsigned step = rp->interval_ms - slept;
            if (step > 50) step = 50;
            struct timespec ts = {0, (long)step * 1000000L};
            nanosleep(&ts, NULL);
            slept += step;
        }
        if (atomic_load(&rp->stop)) break;
        size_t n = cbs_reap(rp->reg, 512);
        if (n > 0) {
            pthread_mutex_lock(&rp->db->mu);
            db_compact_locked(rp->db, rp->reg);
            pthread_mutex_unlock(&rp->db->mu);
        }
    }
    return NULL;
}

/* ---------------- HTTP 服务 ---------------- */

static _Atomic int g_stop = 0;
static void on_signal(int sig) { (void)sig; atomic_store(&g_stop, 1); }

typedef struct {
    int      fd;
    cbs_reg *reg;
    cbdb_t  *db;
    eventq_t *eq;
    char     web_dir[512];
} server_t;

static void http_send(int fd, int status, const char *ctype, const char *body) {
    const char *reason = status == 200 ? "OK" : status == 400 ? "Bad Request"
                       : status == 404 ? "Not Found"
                       : status == 405 ? "Method Not Allowed"
                       : status == 500 ? "Internal Server Error" : "OK";
    char hdr[512];
    int blen = (int)strlen(body);
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: %s; charset=utf-8\r\n"
                        "Content-Length: %d\r\n"
                        "Connection: close\r\n"
                        "Cache-Control: no-store\r\n\r\n",
                        status, reason, ctype, blen);
    if (send(fd, hdr, (size_t)hlen, 0) < 0) return;
    if (blen) {
        size_t off = 0;
        while (off < (size_t)blen) {
            ssize_t w = send(fd, body + off, (size_t)(blen - off), 0);
            if (w <= 0) break;
            off += (size_t)w;
        }
    }
}

static void send_json(int fd, int status, const buf_t *b) {
    http_send(fd, status, "application/json", b->p ? b->p : "");
}

static int read_request(int fd, char *req, size_t cap, char *body,
                       size_t body_cap, size_t *body_len_out) {
    size_t total = 0;
    ssize_t n;
    /* 读到头部结束 */
    while (true) {
        if (total >= cap - 1) return -1;
        n = recv(fd, req + total, cap - 1 - total, 0);
        if (n <= 0) return -1;
        total += (size_t)n;
        req[total] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    char *hend = strstr(req, "\r\n\r\n");
    *hend = '\0';
    const char *cl = strcasestr(req, "Content-Length:");
    long want = 0;
    if (cl) want = strtol(cl + strlen("Content-Length:"), NULL, 10);
    if (want < 0 || (size_t)want > body_cap - 1) return -1;
    char *body_start = hend + 4;
    size_t have = total - (size_t)(body_start - req);
    if (have > (size_t)want) have = (size_t)want;
    memcpy(body, body_start, have);
    body[have] = '\0';
    while (have < (size_t)want) {
        n = recv(fd, body + have, body_cap - 1 - have, 0);
        if (n <= 0) return -1;
        have += (size_t)n;
        body[have] = '\0';
    }
    *body_len_out = have;
    return 0;
}

static void serve_index(server_t *s, int fd) {
    char path[600];
    if (s->web_dir[0])
        snprintf(path, sizeof(path), "%s/index.html", s->web_dir);
    else
        snprintf(path, sizeof(path), "%s", "web/index.html");

    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(path, sizeof(path), "%s", "../web/index.html");
        f = fopen(path, "rb");
    }
    if (!f) {
        buf_t b; buf_init(&b);
        buf_append(&b, "{\"ok\":false,\"error\":\"index not found\"}");
        send_json(fd, 404, &b);
        free(b.p);
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *html = malloc((size_t)sz + 1);
    if (!html) { fclose(f); return; }
    size_t rd = fread(html, 1, (size_t)sz, f);
    html[rd] = '\0';
    fclose(f);
    http_send(fd, 200, "text/html", html);
    free(html);
}

static void handle_api(server_t *s, int fd, const char *method,
                       const char *path, const char *body) {
    cbs_reg *r = s->reg;
    cbdb_t *db = s->db;
    buf_t out;
    buf_init(&out);

    if (strcmp(path, "/api/health") == 0 && strcmp(method, "GET") == 0) {
        buf_printf(&out, "{\"ok\":true,\"service\":\"cbserver\",\"time_ms\":%llu}",
                   (unsigned long long)ms_now());
        send_json(fd, 200, &out); free(out.p); return;
    }

    if (strcmp(path, "/api/stats") == 0 && strcmp(method, "GET") == 0) {
        pthread_mutex_lock(&db->mu);
        size_t rows = db->nrows;
        pthread_mutex_unlock(&db->mu);
        pthread_mutex_lock(&s->eq->mu);
        size_t qdepth = s->eq->n;
        pthread_mutex_unlock(&s->eq->mu);
        buf_printf(&out,
                   "{\"ok\":true,\"callbacks_total_rows\":%zu,"
                   "\"active\":%zu,\"queued_reap\":%zu,"
                   "\"inflight\":%llu,\"started\":%llu,\"completed\":%llu,"
                   "\"removed\":%llu,\"reclaimed\":%llu,"
                   "\"event_queue\":%zu,\"events_processed\":%llu}",
                   rows, cbs_active_count(r), cbs_queued_count(r),
                   (unsigned long long)cbs_inflight_count(r),
                   (unsigned long long)cbs_started_count(r),
                   (unsigned long long)cbs_done_count(r),
                   (unsigned long long)cbs_removed_count(r),
                   (unsigned long long)cbs_reclaimed_count(r), qdepth,
                   (unsigned long long)atomic_load(&s->eq->processed));
        send_json(fd, 200, &out); free(out.p); return;
    }

    if (strcmp(path, "/api/callbacks") == 0 && strcmp(method, "GET") == 0) {
        buf_append(&out, "{\"ok\":true,\"callbacks\":[");
        pthread_mutex_lock(&db->mu);
        for (size_t i = 0; i < db->nrows; i++) {
            db_row_t *row = &db->rows[i];
            int live_st = CBS_ST_RECLAIMED;
            uint64_t runs = 0;
            cbs_status(r, row->id, &live_st, &runs);
            const char *status = row->deleted ? "deleted"
                                : live_st == CBS_ST_ACTIVE ? "active"
                                : "deleted";
            if (i) buf_append(&out, ",");
            buf_printf(&out, "{\"id\":%llu,\"handler\":",
                       (unsigned long long)row->id);
            buf_json_quote(&out, row->handler);
            buf_append(&out, ",\"label\":");
            buf_json_quote(&out, row->label);
            buf_printf(&out,
                       ",\"status\":");
            buf_json_quote(&out, status);
            buf_printf(&out,
                       ",\"live_state\":%d,\"runs\":%llu,\"ts\":%llu}",
                       live_st, (unsigned long long)runs,
                       (unsigned long long)row->ts);
        }
        pthread_mutex_unlock(&db->mu);
        buf_append(&out, "]}");
        send_json(fd, 200, &out); free(out.p); return;
    }

    if (strcmp(path, "/api/callbacks") == 0 && strcmp(method, "POST") == 0) {
        char handler[32] = {0}, label[128] = {0};
        if (json_get_string(body, "handler", handler, sizeof(handler)) != 0)
            snprintf(handler, sizeof(handler), "event.log");
        json_get_string(body, "label", label, sizeof(label));
        const handler_t *h = find_handler(handler);
        if (!h) {
            buf_printf(&out,
                        "{\"ok\":false,\"error\":\"unknown_handler\","
                        "\"message\":\"handler must be event.log / "
                        "metric.count / audit.trace\"}");
            send_json(fd, 400, &out); free(out.p); return;
        }
        cb_ctx_t *cx = calloc(1, sizeof(*cx));
        if (!cx) { send_json(fd, 500, &out); free(out.p); return; }
        cx->magic = CB_CTX_MAGIC;
        snprintf(cx->label, sizeof(cx->label), "%s", label);
        atomic_init(&cx->hits, 0);

        uint64_t id = 0;
        int rc = cbs_add(r, h->fn, cx, ctx_dtor, &id);
        if (rc != CBS_OK) {
            free(cx);
            buf_printf(&out, "{\"ok\":false,\"error\":\"add_failed\",\"rc\":%d}",
                       rc);
            send_json(fd, 500, &out); free(out.p); return;
        }
        uint64_t ts = ms_now();
        buf_t lb; buf_init(&lb);
        buf_printf(&lb, "{\"op\":\"add\",\"id\":%llu,\"handler\":",
                   (unsigned long long)id);
        buf_json_quote(&lb, handler);
        buf_append(&lb, ",\"label\":");
        buf_json_quote(&lb, label);
        buf_printf(&lb, ",\"ts\":%llu}", (unsigned long long)ts);
        pthread_mutex_lock(&db->mu);
        db_add_row_locked(db, id, handler, label, ts);
        db_append_locked(db, lb.p);
        pthread_mutex_unlock(&db->mu);
        free(lb.p);

        buf_printf(&out,
                   "{\"ok\":true,\"id\":%llu,\"handler\":",
                   (unsigned long long)id);
        buf_json_quote(&out, handler);
        buf_append(&out, ",\"label\":");
        buf_json_quote(&out, label);
        buf_append(&out, ",\"status\":\"active\"}");
        send_json(fd, 201, &out); free(out.p); return;
    }

    /* DELETE /api/callbacks/<id> */
    const char *del_prefix = "/api/callbacks/";
    if (strncmp(path, del_prefix, strlen(del_prefix)) == 0 &&
        strcmp(method, "DELETE") == 0) {
        const char *ids = path + strlen(del_prefix);
        if (*ids == '\0' || strchr(ids, '/')) {
            buf_append(&out, "{\"ok\":false,\"error\":\"bad_id\"}");
            send_json(fd, 400, &out); free(out.p); return;
        }
        char *end = NULL;
        unsigned long long idv = strtoull(ids, &end, 10);
        if (!end || *end != '\0' || idv == 0) {
            buf_append(&out, "{\"ok\":false,\"error\":\"bad_id\"}");
            send_json(fd, 400, &out); free(out.p); return;
        }
        uint64_t id = (uint64_t)idv;
        int rc = cbs_remove(r, id);
        if (rc == CBS_OK) {
            uint64_t ts = ms_now();
            char line[160];
            int ln = snprintf(line, sizeof(line),
                              "{\"op\":\"del\",\"id\":%llu,\"ts\":%llu}",
                              (unsigned long long)id,
                              (unsigned long long)ts);
            (void)ln;
            pthread_mutex_lock(&db->mu);
            db_row_t *row = db_find_locked(db, id);
            if (row) row->deleted = 1;
            db_append_locked(db, line);
            pthread_mutex_unlock(&db->mu);
            buf_printf(&out, "{\"ok\":true,\"id\":%llu,\"status\":\"deleted\"}",
                       (unsigned long long)id);
            send_json(fd, 200, &out);
        } else {
            /* 第二次删除 / 未知 id：接口层明确失败（对应契约第三条）。 */
            buf_printf(&out,
                       "{\"ok\":false,\"error\":\"not_found\",\"rc\":%d,"
                       "\"message\":\"callback not found or already deleted\"}",
                       rc);
            send_json(fd, 404, &out);
        }
        free(out.p);
        return;
    }

    if (strcmp(path, "/api/events") == 0 && strcmp(method, "POST") == 0) {
        long ev = json_get_int(body, "event", 0);
        eq_push(s->eq, (int)ev);
        pthread_mutex_lock(&s->eq->mu);
        size_t depth = s->eq->n;
        pthread_mutex_unlock(&s->eq->mu);
        buf_printf(&out, "{\"ok\":true,\"event\":%ld,\"queued\":%zu}", ev,
                   depth);
        send_json(fd, 202, &out); free(out.p); return;
    }

    if (strcmp(path, "/api/reap") == 0 && strcmp(method, "POST") == 0) {
        size_t n = cbs_reap(r, 4096);
        pthread_mutex_lock(&db->mu);
        db_compact_locked(db, r);
        pthread_mutex_unlock(&db->mu);
        buf_printf(&out, "{\"ok\":true,\"reaped\":%zu}", n);
        send_json(fd, 200, &out); free(out.p); return;
    }

    if ((strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) &&
        strcmp(method, "GET") == 0) {
        free(out.p);
        serve_index(s, fd);
        return;
    }

    buf_printf(&out, "{\"ok\":false,\"error\":\"not_found\",\"path\":");
    buf_json_quote(&out, path);
    buf_append(&out, "}");
    send_json(fd, 404, &out);
    free(out.p);
}

/* 连接处理线程参数。 */
typedef struct { int fd; server_t *s; } conn_arg_t;

static void *conn_thread(void *arg) {
    conn_arg_t *ca = arg;
    int fd = ca->fd;
    server_t *s = ca->s;
    free(ca);

    char req[16384];
    char body[65536];
    size_t blen = 0;
    if (read_request(fd, req, sizeof(req), body, sizeof(body), &blen) != 0) {
        close(fd);
        return NULL;
    }
    (void)blen;
    char method[16] = {0}, path[1024] = {0};
    if (sscanf(req, "%15s %1023s", method, path) < 2) {
        http_send(fd, 400, "application/json",
                  "{\"ok\":false,\"error\":\"bad_request\"}");
        close(fd);
        return NULL;
    }
    /* 去掉 query string */
    char *q = strchr(path, '?');
    if (q) *q = '\0';

    handle_api(s, fd, method, path, body);
    close(fd);
    return NULL;
}

int main(void) {
    const char *port_env = getenv("CB_PORT");
    const char *data_env = getenv("CB_DATA");
    const char *web_env = getenv("CB_WEB_DIR");
    const char *reap_env = getenv("CB_REAP_MS");
    int port = port_env ? atoi(port_env) : 18923;
    const char *data_dir = data_env && *data_env ? data_env : "./data";
    unsigned reap_ms = reap_env ? (unsigned)atoi(reap_env) : 2000;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    cbs_reg *reg = cbs_new(4096);
    if (!reg) die("cbs_new");

    cbdb_t db;
    memset(&db, 0, sizeof(db));
    if (db_open(&db, data_dir, reg) != 0) die("db_open");

    eventq_t eq;
    eq_init(&eq, reg);
    pthread_t evth;
    if (pthread_create(&evth, NULL, event_worker, &eq) != 0) die("event thread");

    reaper_t rp = {reg, &db, reap_ms, 0};
    atomic_init(&rp.stop, 0);
    pthread_t rpth;
    if (pthread_create(&rpth, NULL, reaper_main, &rp) != 0) die("reaper thread");

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) die("socket");
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) die("bind");
    if (listen(lfd, 64) != 0) die("listen");

    server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.reg = reg;
    srv.db = &db;
    srv.eq = &eq;
    if (web_env) snprintf(srv.web_dir, sizeof(srv.web_dir), "%s", web_env);

    fprintf(stderr, "cbserver listening on 127.0.0.1:%d data=%s reap=%ums "
                    "rows=%zu\n", port, data_dir, reap_ms, db.nrows);

    /* 用 poll 带 200ms 超时等连接，保证 SIGTERM 后置 g_stop 能很快退出，
     * 不依赖 accept 被信号中断。 */
    while (!atomic_load(&g_stop)) {
        struct pollfd pfd;
        pfd.fd = lfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0 || !(pfd.revents & POLLIN)) continue;

        struct sockaddr_in caddr;
        socklen_t clen = sizeof(caddr);
        int cfd = accept(lfd, (struct sockaddr *)&caddr, &clen);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (atomic_load(&g_stop)) break;
            continue;
        }
        conn_arg_t *ca = calloc(1, sizeof(*ca));
        if (!ca) { close(cfd); continue; }
        ca->fd = cfd;
        ca->s = &srv;
        pthread_t th;
        if (pthread_create(&th, NULL, conn_thread, ca) != 0) {
            free(ca);
            close(cfd);
        } else {
            pthread_detach(th);
        }
    }

    /* 优雅停机：先停事件 worker 与回收线程并 join，再销毁注册表，
     * 避免后台线程访问已释放的 reg/db。每条落盘都 fsync，压缩是原子 rename。 */
    atomic_store(&eq.stop, 1);
    pthread_cond_broadcast(&eq.cv);
    pthread_join(evth, NULL);
    atomic_store(&rp.stop, 1);
    pthread_join(rpth, NULL);

    close(lfd);
    pthread_mutex_destroy(&db.mu);
    if (db.fp) fclose(db.fp);
    free(db.rows);
    pthread_mutex_destroy(&eq.mu);
    pthread_cond_destroy(&eq.cv);
    free(eq.items);
    cbs_destroy(reg);
    return 0;
}
