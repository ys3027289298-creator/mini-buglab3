/*
 * permserver —— 权限位的服务端形态
 *
 *   - 权限位落在服务端真实文件路径上：每次创建/改位都 fchmod 到磁盘，
 *     数据库里 file_permissions 表存同一份记录（path/bits/统计）；
 *   - 写请求由权限门裁决：每次都读内存中的最新位，只读一律 403；
 *   - 改位立刻生效：同一个常开描述符上 fchmod，下一次写判定就按新位；
 *   - 前端 GET / 返回 web/index.html，按接口展示每个文件的权限。
 *
 * 接口：
 *   GET  /api/health
 *   GET  /api/files                 列出权限表（合并数据库与实时门状态）
 *   POST /api/files                 {"name":"x","bits":6} 创建并落位
 *   POST /api/files/<id>/bits       {"bits":4} 改位，立刻生效
 *   POST /api/files/<id>/write      {"data":"abc"} 经权限门写入
 *   GET  /api/files/<id>/write?data=abc  同上（便于浏览器/脚本直试）
 *   GET  /api/decide?bits=4         纯判定：返回只读/可写
 *   DELETE /api/files/<id>           移除记录（不删磁盘文件）
 *   GET  /                          前端
 */
#define _GNU_SOURCE
#include "permbits.h"
#include "permdb.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MAX_CONN 64u
#define MAX_FILES 4096u

/* ---------------- 工具 ---------------- */

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void die(const char *msg) {
    fprintf(stderr, "permserver: %s: %s\n", msg, strerror(errno));
    exit(1);
}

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
    if (!np) die("realloc");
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
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    buf_reserve(b, (size_t)n);
    vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
}

static void buf_json_quote(buf_t *b, const char *s) {
    buf_append(b, "\"");
    for (const unsigned char *q = (const unsigned char *)s; *q; q++) {
        switch (*q) {
        case '"': buf_append(b, "\\\""); break;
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

/* 只解析本服务自己产生的简单 JSON。 */
static int json_get_string(const char *body, const char *key, char *out,
                           size_t cap) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *k = strstr(body, pat);
    if (!k) return -1;
    k += strlen(pat);
    while (*k && *k != ':') k++;
    if (*k != ':') return -1;
    k++;
    while (*k == ' ' || *k == '\t') k++;
    if (*k != '"') return -1;
    k++;
    size_t n = 0;
    while (*k && *k != '"') {
        char c = *k;
        if (c == '\\' && k[1]) {
            k++;
            c = *k;
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
            else if (c == 'r') c = '\r';
        }
        if (n + 1 < cap) out[n++] = c;
        k++;
    }
    out[n] = '\0';
    return 0;
}

static long json_get_int(const char *body, const char *key, long def) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *k = strstr(body, pat);
    if (!k) return def;
    k += strlen(pat);
    while (*k && *k != ':') k++;
    if (*k != ':') return def;
    k++;
    while (*k == ' ' || *k == '\t') k++;
    return strtol(k, NULL, 10);
}

/* ---------------- 文件条目 ---------------- */

typedef struct pfile {
    long long        id;
    char             name[PERMDB_PATH_MAX];   /* 对外名字（相对） */
    char             path[PERMDB_PATH_MAX];   /* 服务端真实路径 */
    perm_gate_t      gate;
    _Atomic int      refs;
    int              removed;                  /* g_mu 保护 */
} pfile_t;

static struct {
    pthread_mutex_t mu;
    pfile_t        *items[MAX_FILES];
    size_t          n;
    char            data_dir[512];
    permdb_t       *db;
} G;

static void g_lock(void) { pthread_mutex_lock(&G.mu); }
static void g_unlock(void) { pthread_mutex_unlock(&G.mu); }

/* 引用计数：调用方必须持有 g_mu 才能拿条目成功。 */
static pfile_t *file_acquire_locked(long long id) {
    for (size_t i = 0; i < G.n; i++) {
        pfile_t *f = G.items[i];
        if (f->id == id && !f->removed) {
            atomic_fetch_add_explicit(&f->refs, 1, memory_order_relaxed);
            return f;
        }
    }
    return NULL;
}

/* 引用计数：数组持 1 份基础引用；每次接口取用再 +1。删除先从数组摘下
 * 并释放基础引用，最后一份引用归还时关闭描述符并 free。 */
static void file_release(pfile_t *f) {
    if (!f) return;
    if (atomic_fetch_sub_explicit(&f->refs, 1, memory_order_acq_rel) == 1) {
        perm_gate_close(&f->gate);
        free(f);
    }
}

/* 安全地建路径：name 不能带分隔符穿越，出来的是 <data>/files/<name>。 */
static int build_path(char out[PERMDB_PATH_MAX], const char *data_dir,
                      const char *name) {
    if (!name || !*name) return -1;
    if (strchr(name, '/') || strstr(name, "..")) return -1;
    int n = snprintf(out, PERMDB_PATH_MAX, "%s/files/%s", data_dir, name);
    if (n < 0 || (size_t)n >= PERMDB_PATH_MAX) { errno = ENAMETOOLONG; return -1; }
    return 0;
}

static int file_add(const char *name, unsigned bits, long long *id_out) {
    if (!perm_valid(bits)) { errno = EINVAL; return -1; }
    char path[PERMDB_PATH_MAX];
    if (build_path(path, G.data_dir, name) != 0) { errno = EINVAL; return -1; }

    pfile_t *f = calloc(1, sizeof(*f));
    if (!f) return -1;
    atomic_init(&f->refs, 1); /* 数组基础引用 */
    f->removed = 0;
    snprintf(f->name, sizeof f->name, "%s", name);
    snprintf(f->path, sizeof f->path, "%s", path);

    if (perm_gate_init(&f->gate, path, bits) != 0) {
        int saved = errno;
        free(f);
        errno = saved;
        return -1;
    }

    long long id = -1;
    if (permdb_upsert(G.db, path, bits, now_ms(), &id) != 0) {
        int saved = errno;
        perm_gate_close(&f->gate);
        free(f);
        errno = saved;
        return -1;
    }
    f->id = id;

    g_lock();
    if (G.n >= MAX_FILES) {
        g_unlock();
        perm_gate_close(&f->gate);
        free(f);
        errno = ENOSPC;
        return -1;
    }
    G.items[G.n++] = f; /* 基础引用移交给数组 */
    g_unlock();

    if (id_out) *id_out = id;
    return 0;
}

static int file_by_name(const char *name, pfile_t **out) {
    char path[PERMDB_PATH_MAX];
    if (build_path(path, G.data_dir, name) != 0) return -1;
    long long id = -1;
    if (permdb_find(G.db, path, &id) != 0) return -1;
    g_lock();
    pfile_t *f = file_acquire_locked(id);
    g_unlock();
    if (!f) return -1;
    *out = f;
    return 0;
}

/* ---------------- HTTP ---------------- */

typedef struct {
    char method[16];
    char path[512];
    char query[512];
    const char *body;
} req_t;

static int read_request(int fd, char *raw, size_t cap, req_t *r) {
    size_t used = 0;
    char tmp[8192];
    for (;;) {
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) return -1;
        if (used + (size_t)n >= cap) return -1;
        memcpy(raw + used, tmp, (size_t)n);
        used += (size_t)n;
        raw[used] = '\0';
        char *he = strstr(raw, "\r\n\r\n");
        if (he) {
            long long clen = 0;
            const char *cl = strcasestr(raw, "content-length:");
            if (cl) clen = atoll(cl + strlen("content-length:"));
            size_t head_len = (size_t)((he + 4) - raw);
            if (clen > 0 && used >= head_len + (size_t)clen) break;
            if (clen <= 0) break;
        }
    }

    char *sp1 = strchr(raw, ' ');
    if (!sp1) return -1;
    size_t mlen = (size_t)(sp1 - raw);
    if (mlen >= sizeof r->method) return -1;
    memcpy(r->method, raw, mlen);
    r->method[mlen] = '\0';

    char *sp2 = strchr(sp1 + 1, ' ');
    if (!sp2) return -1;
    size_t plen = (size_t)(sp2 - (sp1 + 1));
    if (plen >= sizeof r->path) return -1;
    memcpy(r->path, sp1 + 1, plen);
    r->path[plen] = '\0';

    char *qm = strchr(r->path, '?');
    if (qm) {
        size_t qlen = strlen(qm + 1);
        if (qlen >= sizeof r->query) return -1;
        memcpy(r->query, qm + 1, qlen + 1);
        *qm = '\0';
    }
    char *he = strstr(raw, "\r\n\r\n");
    r->body = he ? he + 4 : "";
    return 0;
}

/* query 里取整数值，如 "bits=4&x=1" */
static long query_int(const char *query, const char *key, long def) {
    char pat[32];
    snprintf(pat, sizeof pat, "%s=", key);
    const char *k = strstr(query, pat);
    if (!k) return def;
    return strtol(k + strlen(pat), NULL, 10);
}

static void send_response(int fd, int code, const char *reason,
                          const char *ctype, const char *body, size_t blen) {
    char head[512];
    snprintf(head, sizeof head,
             "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
             "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
             code, reason, ctype, blen);
    send(fd, head, strlen(head), 0);
    if (blen) send(fd, body, blen, 0);
}

static void send_json(int fd, int code, const char *json) {
    send_response(fd, code,
                  code == 200 ? "OK" : code == 201 ? "Created"
                  : code == 400 ? "Bad Request" : code == 403 ? "Forbidden"
                  : code == 404 ? "Not Found" : "Error",
                  "application/json; charset=utf-8", json, strlen(json));
}

static void send_file(int fd, const char *path, const char *ctype) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        send_json(fd, 404, "{\"ok\":false,\"error\":\"front_end_missing\"}");
        return;
    }
    char *data = NULL;
    long n = 0;
    if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return; }
    data = malloc((size_t)n + 1);
    if (!data) { fclose(f); return; }
    size_t got = fread(data, 1, (size_t)n, f);
    fclose(f);
    send_response(fd, 200, "OK", ctype, data, got);
    free(data);
}

/* 条目 JSON：数据库行 + 盘上实时 mode + 权威写判定。 */
static void row_json(buf_t *b, const permdb_row_t *r, unsigned live_bits,
                     int live_ok, const char *name) {
    char rwx[4];
    perm_rwx_string(perm_can_write(live_bits) ? live_bits : live_bits, rwx);
    buf_append(b, "{");
    buf_printf(b, "\"id\":%lld,", r->id);
    buf_append(b, "\"name\":");
    buf_json_quote(b, name);
    buf_append(b, ",\"path\":");
    buf_json_quote(b, r->path);
    buf_printf(b, ",\"bits\":%u,\"mode\":\"%04o\",\"rwx\":", live_bits,
               live_bits << 6);
    buf_json_quote(b, rwx);
    buf_printf(b, ",\"writable\":%s,\"readonly\":%s,\"live\":%s",
               perm_can_write(live_bits) ? "true" : "false",
               perm_can_write(live_bits) ? "false" : "true",
               live_ok ? "true" : "false");
    buf_printf(b, ",\"writes_accepted\":%lld,\"writes_rejected\":%lld",
               r->writes_accepted, r->writes_rejected);
    buf_printf(b, ",\"updated_ms\":%lld}", r->updated_ms);
}

static void handle_files_list(int fd) {
    permdb_row_t *rows = calloc(PERMDB_ROW_MAX, sizeof(*rows));
    if (!rows) { send_json(fd, 500, "{\"ok\":false,\"error\":\"oom\"}"); return; }
    int listed = permdb_list(G.db, rows, PERMDB_ROW_MAX);
    int truncated = 0;
    int n = listed;
    if (n > PERMDB_ROW_MAX) { n = PERMDB_ROW_MAX; truncated = 1; }
    int total = permdb_count(G.db);
    if (total < 0) total = n;
    buf_t b;
    buf_init(&b);
    buf_append(&b, "{\"ok\":true,\"count\":");
    buf_printf(&b, "%d,\"total\":%d,\"truncated\":%s,\"files\":[", n, total,
               truncated ? "true" : "false");
    for (int i = 0; i < n; i++) {
        if (i) buf_append(&b, ",");
        unsigned live = rows[i].bits;
        int live_ok = 0;
        g_lock();
        for (size_t k = 0; k < G.n; k++) {
            pfile_t *f = G.items[k];
            if (f->id == rows[i].id && !f->removed) {
                live = perm_gate_bits(&f->gate);
                live_ok = 1;
                break;
            }
        }
        g_unlock();
        /* 名字：数据库只存绝对路径，这里取 basename。 */
        const char *base = strrchr(rows[i].path, '/');
        base = base ? base + 1 : rows[i].path;
        row_json(&b, &rows[i], live, live_ok, base);
    }
    buf_append(&b, "]}");
    send_json(fd, 200, b.p);
    free(b.p);
    free(rows);
}

static pfile_t *lookup_id(long long id) {
    g_lock();
    pfile_t *f = file_acquire_locked(id);
    g_unlock();
    return f;
}

static void handle_bits_change(int fd, long long id, const char *body) {
    long bits = json_get_int(body, "bits", -1);
    if (bits < 0 || bits > 7) {
        send_json(fd, 400, "{\"ok\":false,\"error\":\"bad_bits\"}");
        return;
    }
    pfile_t *f = lookup_id(id);
    if (!f) { send_json(fd, 404, "{\"ok\":false,\"error\":\"not_found\"}"); return; }
    int rc = perm_gate_set(&f->gate, (unsigned)bits);
    if (rc == 0) {
        permdb_set_bits(G.db, f->id, (unsigned)bits, now_ms());
        char rwx[4];
        char json[256];
        perm_rwx_string((unsigned)bits, rwx);
        snprintf(json, sizeof json,
                 "{\"ok\":true,\"id\":%lld,\"bits\":%ld,\"mode\":\"%04lo\","
                 "\"rwx\":\"%s\",\"writable\":%s}",
                 f->id, bits, bits << 6, rwx,
                 perm_can_write((unsigned)bits) ? "true" : "false");
        send_json(fd, 200, json);
    } else {
        send_json(fd, 500, "{\"ok\":false,\"error\":\"fchmod_failed\"}");
    }
    file_release(f);
}

static void handle_write(int fd, long long id, const char *data) {
    pfile_t *f = lookup_id(id);
    if (!f) { send_json(fd, 404, "{\"ok\":false,\"error\":\"not_found\"}"); return; }
    size_t n = strlen(data);
    errno = 0;
    long got = perm_gate_write(&f->gate, data, n);
    unsigned bits = perm_gate_bits(&f->gate);
    char rwx[4];
    perm_rwx_string(bits, rwx);
    if (got >= 0) {
        permdb_record_write(G.db, f->id, 1);
        char json[256];
        snprintf(json, sizeof json,
                 "{\"ok\":true,\"written\":%ld,\"bits\":%u,\"rwx\":\"%s\"}", got,
                 bits, rwx);
        send_json(fd, 200, json);
    } else {
        permdb_record_write(G.db, f->id, 0);
        char json[256];
        snprintf(json, sizeof json,
                 "{\"ok\":false,\"error\":\"readonly\",\"bits\":%u,"
                 "\"rwx\":\"%s\",\"detail\":\"write refused by permission gate\"}",
                 bits, rwx);
        send_json(fd, 403, json);
    }
    file_release(f);
}

static void handle_create(int fd, const char *body) {
    char name[PERMDB_PATH_MAX] = {0};
    if (json_get_string(body, "name", name, sizeof name) != 0) {
        send_json(fd, 400, "{\"ok\":false,\"error\":\"missing_name\"}");
        return;
    }
    long bits = json_get_int(body, "bits", -1);
    if (bits < 0 || bits > 7) {
        send_json(fd, 400, "{\"ok\":false,\"error\":\"bad_bits\"}");
        return;
    }
    pfile_t *existing = NULL;
    if (file_by_name(name, &existing) == 0) {
        int rc = perm_gate_set(&existing->gate, (unsigned)bits);
        permdb_set_bits(G.db, existing->id, (unsigned)bits, now_ms());
        long long id = existing->id;
        file_release(existing);
        if (rc != 0) {
            send_json(fd, 500, "{\"ok\":false,\"error\":\"set_failed\"}");
            return;
        }
        char json[128];
        snprintf(json, sizeof json, "{\"ok\":true,\"id\":%lld,\"updated\":true}",
                 id);
        send_json(fd, 200, json);
        return;
    }
    long long id = -1;
    if (file_add(name, (unsigned)bits, &id) != 0) {
        send_json(fd, 400, "{\"ok\":false,\"error\":\"create_failed\"}");
        return;
    }
    char json[128];
    snprintf(json, sizeof json, "{\"ok\":true,\"id\":%lld,\"created\":true}",
             id);
    send_json(fd, 201, json);
}

static void handle_delete(int fd, long long id) {
    g_lock();
    pfile_t *found = NULL;
    for (size_t i = 0; i < G.n; i++) {
        if (G.items[i]->id == id) {
            found = G.items[i];
            G.items[i] = G.items[G.n - 1];
            G.n--;
            found->removed = 1;
            break;
        }
    }
    g_unlock();
    if (!found) {
        send_json(fd, 404, "{\"ok\":false,\"error\":\"not_found\"}");
        return;
    }
    /* 行从权限表里一并移除；磁盘文件保留。 */
    permdb_delete(G.db, found->id);
    send_json(fd, 200, "{\"ok\":true,\"removed\":true}");
    file_release(found); /* 数组基础引用 */
}

static void route(int fd, req_t *r) {
    if (strcmp(r->path, "/api/health") == 0) {
        send_json(fd, 200, "{\"ok\":true,\"service\":\"permserver\"}");
        return;
    }
    if (strcmp(r->path, "/api/files") == 0 && strcmp(r->method, "GET") == 0) {
        handle_files_list(fd);
        return;
    }
    if (strcmp(r->path, "/api/files") == 0 && strcmp(r->method, "POST") == 0) {
        handle_create(fd, r->body);
        return;
    }
    if (strcmp(r->path, "/api/decide") == 0) {
        long bits = query_int(r->query, "bits", 4);
        if (bits < 0 || bits > 7) {
            send_json(fd, 400, "{\"ok\":false,\"error\":\"bad_bits\"}");
            return;
        }
        char rwx[4];
        perm_rwx_string((unsigned)bits, rwx);
        char json[128];
        snprintf(json, sizeof json,
                 "{\"ok\":true,\"bits\":%ld,\"mode\":\"%04lo\",\"rwx\":\"%s\","
                 "\"writable\":%s,\"readonly\":%s}",
                 bits, bits << 6, rwx,
                 perm_can_write((unsigned)bits) ? "true" : "false",
                 perm_can_write((unsigned)bits) ? "false" : "true");
        send_json(fd, 200, json);
        return;
    }

    if (strncmp(r->path, "/api/files/", 11) == 0) {
        long long id = strtoll(r->path + 11, NULL, 10);
        const char *tail = strchr(r->path + 11, '/');
        if (id <= 0) { send_json(fd, 404, "{\"ok\":false,\"error\":\"not_found\"}"); return; }
        if (tail && strcmp(tail, "/bits") == 0 &&
            strcmp(r->method, "POST") == 0) {
            handle_bits_change(fd, id, r->body);
            return;
        }
        if (tail && strcmp(tail, "/write") == 0) {
            char data[1024] = {0};
            if (strcmp(r->method, "POST") == 0)
                json_get_string(r->body, "data", data, sizeof data);
            else
                snprintf(data, sizeof data, "%s", r->query);
            handle_write(fd, id, data);
            return;
        }
        if (!tail && strcmp(r->method, "DELETE") == 0) {
            handle_delete(fd, id);
            return;
        }
    }

    if (strcmp(r->path, "/") == 0 || strcmp(r->path, "/index.html") == 0) {
        char p[700];
        snprintf(p, sizeof p, "%s/index.html", getenv("PERM_WEB_DIR") ?: "web");
        send_file(fd, p, "text/html; charset=utf-8");
        return;
    }
    if (strcmp(r->path, "/app.js") == 0) {
        char p[700];
        snprintf(p, sizeof p, "%s/app.js", getenv("PERM_WEB_DIR") ?: "web");
        send_file(fd, p, "application/javascript; charset=utf-8");
        return;
    }
    if (strcmp(r->path, "/styles.css") == 0) {
        char p[700];
        snprintf(p, sizeof p, "%s/styles.css",
                 getenv("PERM_WEB_DIR") ?: "web");
        send_file(fd, p, "text/css; charset=utf-8");
        return;
    }
    send_json(fd, 404, "{\"ok\":false,\"error\":\"no_route\"}");
}

typedef struct { int fd; } conn_arg_t;

static void *conn_main(void *arg) {
    conn_arg_t *ca = arg;
    int fd = ca->fd;
    free(ca);
    char raw[65536];
    req_t r;
    memset(&r, 0, sizeof r);
    if (read_request(fd, raw, sizeof raw, &r) == 0) {
        /* 给 read_request 的 body 指针落在 raw 内，长度由 Content-Length
         * 限制；这里直接以 NUL 截断，body 一定在 raw 范围内。 */
        route(fd, &r);
    }
    close(fd);
    return NULL;
}

/* ---------------- 启动 ---------------- */

static void load_from_db(void) {
    permdb_row_t *rows = calloc(PERMDB_ROW_MAX, sizeof(*rows));
    if (!rows) die("rows alloc");
    int n = permdb_list(G.db, rows, PERMDB_ROW_MAX);
    for (int i = 0; i < n; i++) {
        const char *base = strrchr(rows[i].path, '/');
        base = base ? base + 1 : rows[i].path;
        pfile_t *f = calloc(1, sizeof(*f));
        if (!f) die("file alloc");
        atomic_init(&f->refs, 1);
        snprintf(f->name, sizeof f->name, "%s", base);
        snprintf(f->path, sizeof f->path, "%s", rows[i].path);
        f->id = rows[i].id;
        /* 磁盘文件可能已被删掉：用 DB 里的位重新创建。 */
        if (perm_gate_init(&f->gate, f->path, rows[i].bits) != 0) {
            fprintf(stderr, "permserver: restore %s failed: %s\n", f->path,
                    strerror(errno));
            free(f);
            continue;
        }
        g_lock();
        if (G.n < MAX_FILES) {
            G.items[G.n++] = f; /* 基础引用移交给数组 */
        } else {
            perm_gate_close(&f->gate);
            free(f);
        }
        g_unlock();
    }
    free(rows);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    const char *data_dir = getenv("PERM_DATA") ?: "./data";
    const char *web_dir = getenv("PERM_WEB_DIR") ?: "../web";
    int port = atoi(getenv("PERM_PORT") ?: "18081");

    mkdir(data_dir, 0755);
    char files_dir[600], db_path[700];
    snprintf(files_dir, sizeof files_dir, "%s/files", data_dir);
    mkdir(files_dir, 0755);
    snprintf(db_path, sizeof db_path, "%s/permissions.db", data_dir);

    pthread_mutex_init(&G.mu, NULL);
    snprintf(G.data_dir, sizeof G.data_dir, "%s", data_dir);
    if (permdb_open(&G.db, db_path) != 0) die("open permission table");
    load_from_db();

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) die("socket");
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) != 0) die("bind");
    if (listen(srv, 128) != 0) die("listen");

    fprintf(stderr, "permserver: listening on 127.0.0.1:%d\n", port);
    fprintf(stderr, "permserver: data=%s db=%s web=%s\n", data_dir, db_path,
            web_dir);
    (void)web_dir;

    for (;;) {
        int cfd = accept(srv, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        conn_arg_t *ca = malloc(sizeof(*ca));
        if (!ca) { close(cfd); continue; }
        ca->fd = cfd;
        pthread_t th;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &at, conn_main, ca) != 0) {
            close(cfd);
            free(ca);
        }
        pthread_attr_destroy(&at);
    }
    return 0;
}
