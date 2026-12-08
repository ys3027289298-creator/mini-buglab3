/*
 * rowserver —— 日志表的 HTTP 接口 + 前端静态页。
 *
 * 路由:
 *   GET  /                -> webroot/index.html（长度展示前端）
 *   GET  /healthz         -> {"ok":true}
 *   GET  /api/stats       -> 总量/截断数/耗时汇总
 *   GET  /api/rows?limit=N&site=TAG -> 最近格式化日志（含每次实际长度）
 *   POST /api/format      -> 对 {"id","name","score","cap","site"} 执行一次
 *                            容量受限 row_format，落库并返回实际长度/截断/输出
 *
 * 每个连接一个线程；SQLite 句柄由全局互斥锁保护。仅绑定 127.0.0.1。
 */
#define _GNU_SOURCE
#include "sprintf2.h"
#include "rowlog.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ---------------- 动态字符串 ---------------- */
typedef struct { char *p; size_t len, cap; } sbuf_t;

static int sb_reserve(sbuf_t *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 0;
    size_t nc = b->cap ? b->cap * 2 : 4096;
    while (nc < b->len + extra + 1) nc *= 2;
    char *np = realloc(b->p, nc);
    if (!np) return -1;
    b->p = np; b->cap = nc;
    return 0;
}
static void sb_put(sbuf_t *b, const char *s) {
    size_t n = strlen(s);
    if (sb_reserve(b, n) != 0) return;
    memcpy(b->p + b->len, s, n);
    b->len += n; b->p[b->len] = '\0';
}
static void sb_printf(sbuf_t *b, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    va_list ap2; va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (n < 0) { va_end(ap); return; }
    if (sb_reserve(b, (size_t)n) != 0) { va_end(ap); return; }
    vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);
    b->len += (size_t)n; b->p[b->len] = '\0';
    va_end(ap);
}
static void sb_json_string(sbuf_t *out, const char *s) {
    if (!s) s = "";
    sb_put(out, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        switch (*p) {
            case '"':  sb_put(out, "\\\""); break;
            case '\\': sb_put(out, "\\\\"); break;
            case '\b': sb_put(out, "\\b"); break;
            case '\f': sb_put(out, "\\f"); break;
            case '\n': sb_put(out, "\\n"); break;
            case '\r': sb_put(out, "\\r"); break;
            case '\t': sb_put(out, "\\t"); break;
            default:
                if (*p < 0x20) {
                    sb_printf(out, "\\u%04x", *p);
                } else if (*p < 0x80) {
                    char c[2] = {(char)*p, 0};
                    sb_put(out, c);
                } else {
                    /* 合法 UTF-8 序列原样透传；按字节截断可能把一个多字节
                       字符切在末尾形成残缺序列，JSON 层用 U+FFFD 归一，
                       保证响应始终是合法 UTF-8/JSON（字节级截断语义不变）。 */
                    unsigned b0 = *p, seqlen, k;
                    if ((b0 & 0xE0) == 0xC0) seqlen = 2;
                    else if ((b0 & 0xF0) == 0xE0) seqlen = 3;
                    else if ((b0 & 0xF8) == 0xF0) seqlen = 4;
                    else seqlen = 1; /* 孤立续字节/非法首字节 */
                    int valid = (seqlen >= 2);
                    for (k = 1; k < seqlen && valid; ++k) {
                        unsigned char bk = p[k];
                        if (bk == 0 || (bk & 0xC0) != 0x80) valid = 0;
                    }
                    if (valid) {
                        char seq[5];
                        for (k = 0; k < seqlen; ++k) seq[k] = (char)p[k];
                        seq[seqlen] = '\0';
                        sb_put(out, seq);
                        p += (ptrdiff_t)(seqlen - 1); /* 循环末尾还会 ++p */
                    } else {
                        sb_put(out, "\xEF\xBF\xBD"); /* U+FFFD */
                    }
                }
        }
    }
    sb_put(out, "\"");
}

/* ---------------- 极简 JSON 字段提取（仅用于受控的 POST 体） ---------------- */
static const char *json_find_key(const char *body, const char *key) {
    char pat[80];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(body, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p && *p != ':') p++;
    return *p == ':' ? p + 1 : NULL;
}
static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int json_get_string(const char *body, const char *key, char *out, size_t outsz) {
    const char *p = json_find_key(body, key);
    if (!p) return -1;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return -1;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
                case '"': if (n + 1 < outsz) out[n++] = '"'; break;
                case '\\': if (n + 1 < outsz) out[n++] = '\\'; break;
                case '/': if (n + 1 < outsz) out[n++] = '/'; break;
                case 'b': if (n + 1 < outsz) out[n++] = '\b'; break;
                case 'f': if (n + 1 < outsz) out[n++] = '\f'; break;
                case 'n': if (n + 1 < outsz) out[n++] = '\n'; break;
                case 'r': if (n + 1 < outsz) out[n++] = '\r'; break;
                case 't': if (n + 1 < outsz) out[n++] = '\t'; break;
                case 'u': {
                    unsigned cp = 0;
                    int ok = 1;
                    for (int k = 1; k <= 4; ++k) { int d = hexval(p[k]); if (d < 0) { ok = 0; break; } cp = (cp << 4) | (unsigned)d; }
                    if (!ok) { if (n + 1 < outsz) out[n++] = *p; break; }
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && p[1] == '\\' && p[2] == 'u') {
                        unsigned lo = 0; int lok = 1;
                        for (int k = 3; k <= 6; ++k) { int d = hexval(p[k]); if (d < 0) { lok = 0; break; } lo = (lo << 4) | (unsigned)d; }
                        if (lok && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                    }
                    char utf[4]; int m = 0;
                    if (cp < 0x80) utf[m++] = (char)cp;
                    else if (cp < 0x800) { utf[m++] = (char)(0xC0 | (cp >> 6)); utf[m++] = (char)(0x80 | (cp & 0x3F)); }
                    else if (cp < 0x10000) { utf[m++] = (char)(0xE0 | (cp >> 12)); utf[m++] = (char)(0x80 | ((cp >> 6) & 0x3F)); utf[m++] = (char)(0x80 | (cp & 0x3F)); }
                    else { utf[m++] = (char)(0xF0 | (cp >> 18)); utf[m++] = (char)(0x80 | ((cp >> 12) & 0x3F)); utf[m++] = (char)(0x80 | ((cp >> 6) & 0x3F)); utf[m++] = (char)(0x80 | (cp & 0x3F)); }
                    for (int k = 0; k < m && n + 1 < outsz; ++k) out[n++] = utf[k];
                    break;
                }
                default: if (n + 1 < outsz) out[n++] = *p; break;
            }
            p++;
        } else {
            if (n + 1 < outsz) out[n++] = *p;
            p++;
        }
    }
    out[n] = '\0';
    return 0;
}
static int json_get_long(const char *body, const char *key, long *out) {
    const char *p = json_find_key(body, key);
    if (!p) return -1;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p == '"') p++;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return -1;
    *out = v;
    return 0;
}
static int json_get_double(const char *body, const char *key, double *out) {
    const char *p = json_find_key(body, key);
    if (!p) return -1;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p == '"') p++;
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p) return -1;
    *out = v;
    return 0;
}

static void url_decode(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '+') { *w++ = ' '; r++; }
        else if (*r == '%' && r[1] && r[2]) {
            int hi = hexval(r[1]), lo = hexval(r[2]);
            if (hi >= 0 && lo >= 0) { *w++ = (char)((hi << 4) | lo); r += 3; }
            else { *w++ = *r++; }
        } else *w++ = *r++;
    }
    *w = '\0';
}

/* ---------------- 全局 DB 与响应 ---------------- */
static void *g_db = NULL;
static pthread_mutex_t g_db_mtx = PTHREAD_MUTEX_INITIALIZER;
static const char *g_webroot = "web";

static void send_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; break; }
        off += (size_t)w;
    }
}
static void send_response(int fd, int status, const char *reason,
                          const char *ctype, const char *body, size_t bodylen) {
    sbuf_t h = {0};
    sb_printf(&h, "HTTP/1.1 %d %s\r\n", status, reason);
    sb_printf(&h, "Content-Type: %s\r\n", ctype);
    sb_printf(&h, "Content-Length: %zu\r\n", bodylen);
    sb_put(&h, "Connection: close\r\n");
    sb_put(&h, "Cache-Control: no-store\r\n");
    sb_put(&h, "Access-Control-Allow-Origin: *\r\n");
    sb_put(&h, "\r\n");
    send_all(fd, h.p, h.len);
    if (body && bodylen) send_all(fd, body, bodylen);
    free(h.p);
}
static void send_json(int fd, int status, const char *reason, const sbuf_t *b) {
    send_response(fd, status, reason, "application/json; charset=utf-8", b->p, b->len);
}

/* ---------------- API: /api/rows ---------------- */
typedef struct { sbuf_t *sb; int first; int count; } rows_ctx_t;
static int rows_callback(void *ctxp, const rowlog_entry_t *e) {
    rows_ctx_t *c = (rows_ctx_t *)ctxp;
    if (!c->first) sb_put(c->sb, ",");
    c->first = 0;
    sb_printf(c->sb,
        "{\"id\":%lld,\"ts_ns\":%lld,\"site\":", (long long)e->row_id, (long long)e->ts_ns);
    sb_json_string(c->sb, e->site);
    sb_printf(c->sb, ",\"rec_id\":%d,\"name\":", e->rec_id);
    sb_json_string(c->sb, e->name);
    char num[64]; snprintf(num, sizeof num, "%.17g", e->score);
    sb_printf(c->sb, ",\"score\":%s,\"cap\":%zu,\"line_len\":%d,\"truncated\":%s,"
                     "\"latency_ns\":%lld,\"line\":",
              num, e->cap, e->line_len, e->truncated ? "true" : "false",
              (long long)e->latency_ns);
    sb_json_string(c->sb, e->line);
    sb_put(c->sb, "}");
    c->count++;
    return 0;
}
static void handle_rows(int fd, const char *query) {
    int limit = 100, offset = 0;
    char site[64] = {0};
    if (query) {
        char q[1024]; snprintf(q, sizeof q, "%s", query);
        char *save = NULL, *kv = strtok_r(q, "&", &save);
        while (kv) {
            if (!strncmp(kv, "limit=", 6)) limit = atoi(kv + 6);
            else if (!strncmp(kv, "offset=", 7)) offset = atoi(kv + 7);
            else if (!strncmp(kv, "site=", 5)) { snprintf(site, sizeof site, "%s", kv + 5); url_decode(site); }
            kv = strtok_r(NULL, "&", &save);
        }
    }
    if (limit < 1) limit = 1;
    if (limit > 500) limit = 500;
    if (offset < 0) offset = 0;

    sbuf_t body = {0};
    sb_put(&body, "{\"ok\":true,\"rows\":[");
    rows_ctx_t ctx = {&body, 1, 0};
    pthread_mutex_lock(&g_db_mtx);
    int n = rowlog_for_each(g_db, limit, offset, site[0] ? site : NULL, rows_callback, &ctx);
    pthread_mutex_unlock(&g_db_mtx);
    sb_printf(&body, "],\"returned\":%d}", n < 0 ? 0 : ctx.count);
    send_json(fd, 200, "OK", &body);
    free(body.p);
}

/* ---------------- API: /api/stats ---------------- */
static void handle_stats(int fd) {
    int64_t total = 0, trunc = 0, maxlat = 0; double avglat = 0;
    pthread_mutex_lock(&g_db_mtx);
    int rc = rowlog_stats(g_db, &total, &trunc, &avglat, &maxlat);
    pthread_mutex_unlock(&g_db_mtx);
    sbuf_t b = {0};
    if (rc != 0) {
        sb_put(&b, "{\"ok\":false,\"error\":\"stats failed\"}");
        send_json(fd, 500, "Internal Server Error", &b);
    } else {
        sb_printf(&b, "{\"ok\":true,\"total\":%lld,\"truncated\":%lld,"
                      "\"avg_latency_ns\":%.1f,\"max_latency_ns\":%lld}",
                  (long long)total, (long long)trunc, avglat, (long long)maxlat);
        send_json(fd, 200, "OK", &b);
    }
    free(b.p);
}

/* ---------------- API: POST /api/format ---------------- */
static void handle_format(int fd, const char *body, size_t bodylen) {
    char name[1024] = {0}, site[64] = "api_manual";
    long id = 0, cap = 64; double score = 0.0;
    json_get_long(body, "id", &id);
    json_get_string(body, "name", name, sizeof name);
    json_get_double(body, "score", &score);
    json_get_long(body, "cap", &cap);
    char site_in[64] = {0};
    if (json_get_string(body, "site", site_in, sizeof site_in) == 0 && site_in[0]) {
        int ok = 1;
        for (char *p = site_in; *p; ++p)
            if (!(((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                  (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' || *p == '.'))) { ok = 0; break; }
        if (ok && strlen(site_in) <= 32) snprintf(site, sizeof site, "%s", site_in);
    }
    if (cap < 1 || cap > 65536) {
        sbuf_t b = {0};
        sb_put(&b, "{\"ok\":false,\"error\":\"cap must be an integer in [1,65536]\"}");
        send_json(fd, 400, "Bad Request", &b);
        free(b.p);
        return;
    }
    (void)bodylen;

    row_t r = {(int)id, name, score};
    char *out = malloc((size_t)cap);
    if (!out) {
        sbuf_t b = {0}; sb_put(&b, "{\"ok\":false,\"error\":\"oom\"}");
        send_json(fd, 500, "Internal Server Error", &b); free(b.p); return;
    }
    int trunc = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int n = row_format_ex(&r, out, (size_t)cap, &trunc);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    int64_t lat = (int64_t)(t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec);

    rowlog_entry_t e;
    memset(&e, 0, sizeof e);
    e.ts_ns = rowlog_now_ns();
    e.site = site; e.rec_id = r.id; e.name = name; e.score = score;
    e.cap = (size_t)cap; e.line_len = n; e.truncated = trunc;
    e.latency_ns = lat; e.line = out;
    pthread_mutex_lock(&g_db_mtx);
    int64_t rowid = rowlog_insert(g_db, &e);
    pthread_mutex_unlock(&g_db_mtx);

    sbuf_t b = {0};
    sb_printf(&b, "{\"ok\":true,\"row_id\":%lld,\"site\":", (long long)rowid);
    sb_json_string(&b, site);
    sb_printf(&b, ",\"cap\":%ld,\"n\":%d,\"truncated\":%s,\"latency_ns\":%lld,\"line\":",
              cap, n, trunc ? "true" : "false", (long long)lat);
    sb_json_string(&b, out);
    sb_put(&b, "}");
    send_json(fd, 200, "OK", &b);
    free(b.p);
    free(out);
}

/* ---------------- 静态前端 ---------------- */
static void serve_index(int fd) {
    char path[1024];
    snprintf(path, sizeof path, "%s/index.html", g_webroot);
    FILE *f = fopen(path, "rb");
    if (!f) {
        const char *msg = "{\"ok\":false,\"error\":\"index.html not found\"}";
        send_response(fd, 404, "Not Found", "application/json; charset=utf-8", msg, strlen(msg));
        return;
    }
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || st.st_size > 4 * 1024 * 1024) { fclose(f); send_response(fd, 500, "Internal Server Error", "text/plain", "stat", 4); return; }
    size_t len = (size_t)st.st_size;
    char *buf = malloc(len ? len : 1);
    size_t rd = fread(buf, 1, len, f);
    fclose(f);
    send_response(fd, 200, "OK", "text/html; charset=utf-8", buf, rd);
    free(buf);
}

/* ---------------- 连接处理 ---------------- */
static void *conn_thread(void *arg) {
    int fd = (int)(intptr_t)arg;
    char *req = malloc(1 << 20);
    if (!req) { close(fd); return NULL; }
    size_t len = 0;
    ssize_t rd;
    /* 读满请求头 */
    while (len < (1 << 20) - 1) {
        rd = recv(fd, req + len, (size_t)(1 << 20) - 1 - len, 0);
        if (rd <= 0) break;
        len += (size_t)rd;
        req[len] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    if (len == 0 || !strstr(req, "\r\n\r\n")) { free(req); close(fd); return NULL; }

    char *hend = strstr(req, "\r\n\r\n");
    char *body = hend + 4;
    *hend = '\0';
    size_t header_len = (size_t)(hend - req);

    /* 解析 Content-Length（大小写不敏感的简单查找） */
    long content_length = 0;
    char *cl = strstr(req, "Content-Length:");
    if (!cl) cl = strstr(req, "content-length:");
    if (cl) content_length = strtol(cl + 15, NULL, 10);
    if (content_length > 65536) {
        send_response(fd, 413, "Payload Too Large", "application/json",
                      "{\"ok\":false,\"error\":\"body too large\"}", 38);
        free(req); close(fd); return NULL;
    }
    /* 补齐 body */
    size_t have_body = len - (header_len + 4);
    while ((long)have_body < content_length && len < (1 << 20) - 1) {
        rd = recv(fd, req + len, (size_t)(1 << 20) - 1 - len, 0);
        if (rd <= 0) break;
        len += (size_t)rd;
        have_body += (size_t)rd;
    }
    if (content_length > 0) body[content_length] = '\0';

    /* 请求行: METHOD PATH HTTP/1.1 */
    char method[16] = {0}, target[1024] = {0};
    if (sscanf(req, "%15s %1023s", method, target) != 2) {
        send_response(fd, 400, "Bad Request", "text/plain", "bad request", 12);
        free(req); close(fd); return NULL;
    }
    char *q = strchr(target, '?');
    char *query = NULL;
    if (q) { *q = '\0'; query = q + 1; }

    if (!strcmp(method, "GET") && (!strcmp(target, "/") || !strcmp(target, "/index.html"))) {
        serve_index(fd);
    } else if (!strcmp(method, "GET") && !strcmp(target, "/healthz")) {
        const char *m = "{\"ok\":true}";
        send_response(fd, 200, "OK", "application/json; charset=utf-8", m, strlen(m));
    } else if (!strcmp(method, "GET") && !strcmp(target, "/api/stats")) {
        handle_stats(fd);
    } else if (!strcmp(method, "GET") && !strcmp(target, "/api/rows")) {
        handle_rows(fd, query);
    } else if (!strcmp(method, "POST") && !strcmp(target, "/api/format")) {
        handle_format(fd, body, (size_t)content_length);
    } else {
        const char *m = "{\"ok\":false,\"error\":\"not found\"}";
        send_response(fd, 404, "Not Found", "application/json; charset=utf-8", m, strlen(m));
    }
    free(req);
    close(fd);
    return NULL;
}

static void usage(const char *prog) {
    fprintf(stderr, "usage: %s [--db PATH] [--webroot DIR] [--port N] [--host IP]\n", prog);
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *dbpath = "rowlog.db";
    int port = 18080;
    const char *host = "127.0.0.1";
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--db") && i + 1 < argc) dbpath = argv[++i];
        else if (!strcmp(argv[i], "--webroot") && i + 1 < argc) g_webroot = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--host") && i + 1 < argc) host = argv[++i];
        else { usage(argv[0]); return 2; }
    }

    signal(SIGPIPE, SIG_IGN);
    if (rowlog_open(dbpath, &g_db) != 0 || rowlog_init(g_db) != 0) {
        fprintf(stderr, "rowserver: cannot open db %s\n", dbpath);
        return 1;
    }

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (!inet_pton(AF_INET, host, &addr.sin_addr)) { perror("inet_pton"); return 1; }
    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) != 0) { perror("bind"); return 1; }
    if (listen(srv, 16) != 0) { perror("listen"); return 1; }
    printf("ROWSERVER listening http://%s:%d db=%s webroot=%s\n", host, port, dbpath, g_webroot);

    for (;;) {
        struct sockaddr_in cli; socklen_t cl = sizeof cli;
        int cfd = accept(srv, (struct sockaddr *)&cli, &cl);
        if (cfd < 0) { if (errno == EINTR) continue; perror("accept"); continue; }
        pthread_t th;
        if (pthread_create(&th, NULL, conn_thread, (void *)(intptr_t)cfd) != 0) {
            close(cfd);
        } else {
            pthread_detach(th);
        }
    }
    /* 不可达：进程随信号结束 */
    close(srv);
    rowlog_close(g_db);
    return 0;
}
