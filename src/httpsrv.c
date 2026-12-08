#define _GNU_SOURCE
#include "httpsrv.h"

#include "minjson.h"
#include "changelog.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>
#include <ctype.h>

/* ---------- 动态字符串 ---------- */
typedef struct {
    char *p;
    size_t len, cap;
} dstr_t;

static void ds_init(dstr_t *d) { d->p = malloc(1); d->p[0] = 0; d->len = 0; d->cap = 1; }
static void ds_free(dstr_t *d) { free(d->p); d->p = NULL; }

static int ds_reserve(dstr_t *d, size_t extra) {
    if (d->len + extra + 1 <= d->cap) return 0;
    size_t nc = d->cap ? d->cap : 16;
    while (nc < d->len + extra + 1) nc *= 2;
    char *np = realloc(d->p, nc);
    if (!np) return -1;
    d->p = np; d->cap = nc;
    return 0;
}

static void ds_append(dstr_t *d, const char *s) {
    size_t n = strlen(s);
    if (ds_reserve(d, n) != 0) return;
    memcpy(d->p + d->len, s, n + 1);
    d->len += n;
}

static void ds_appendf(dstr_t *d, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    if (ds_reserve(d, (size_t)n) != 0) { va_end(ap2); return; }
    vsnprintf(d->p + d->len, d->cap - d->len, fmt, ap2);
    va_end(ap2);
    d->len += (size_t)n;
}

/* ---------- socket 工具 ---------- */

static int send_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void send_response(int fd, int code, const char *reason,
                         const char *ctype, const char *body, size_t body_len) {
    char hdr[640];
    int hn = snprintf(hdr, sizeof hdr,
                      "HTTP/1.1 %d %s\r\n"
                      "Content-Type: %s; charset=utf-8\r\n"
                      "Content-Length: %zu\r\n"
                      "Connection: close\r\n"
                      "X-Lock-Hierarchy: NET(1)->STORE(2)->LOG(3)\r\n"
                      "\r\n",
                      code, reason, ctype, body_len);
    if (hn < 0 || (size_t)hn >= sizeof hdr) return;
    if (send_all(fd, hdr, (size_t)hn) != 0) return;
    if (body && body_len) send_all(fd, body, body_len);
}

static void send_json(int fd, int code, const dstr_t *body) {
    send_response(fd, code, code == 200 ? "OK" : "Error",
                  "application/json", body->p, body->len);
}

/* ---------- 路由处理 ---------- */

static void handle_health(int fd) {
    dstr_t d; ds_init(&d);
    ds_append(&d, "{\"ok\":true}");
    send_json(fd, 200, &d);
    ds_free(&d);
}

static void handle_config(int fd, cfg_system_t *sys) {
    char net[16384], store[16384];
    if (cfgdb_config_object_json(&sys->db, CFG_KIND_NET, net, sizeof net) != 0 ||
        cfgdb_config_object_json(&sys->db, CFG_KIND_STORE, store, sizeof store) != 0) {
        dstr_t d; ds_init(&d);
        ds_append(&d, "{\"error\":\"config read failed\"}");
        send_json(fd, 500, &d); ds_free(&d);
        return;
    }
    dstr_t d; ds_init(&d);
    ds_appendf(&d, "{\"net\":%s,\"store\":%s}", net, store);
    send_json(fd, 200, &d);
    ds_free(&d);
}

static void handle_changes_list(int fd, cfg_system_t *sys) {
    enum { MAX_RECS = 128 };
    cl_record_t *recs = calloc(MAX_RECS, sizeof(*recs));
    if (!recs) {
        dstr_t d; ds_init(&d); ds_append(&d, "{\"error\":\"oom\"}");
        send_json(fd, 500, &d); ds_free(&d); return;
    }
    int n = changelog_read_all(&sys->log, recs, MAX_RECS);
    dstr_t d; ds_init(&d);
    ds_append(&d, "{\"records\":[");
    for (int i = 0; i < n; i++) {
        if (i) ds_append(&d, ",");
        ds_appendf(&d,
            "{\"seq\":%lld,\"ts_ms\":%lld,\"change_id\":%lld,\"kind\":%d,\"result\":%d,"
            "\"net\":%s,\"store\":%s}",
            recs[i].seq, recs[i].ts_ms, recs[i].change_id, recs[i].kind, recs[i].result,
            recs[i].net_json[0] ? recs[i].net_json : "null",
            recs[i].store_json[0] ? recs[i].store_json : "null");
    }
    ds_append(&d, "]}");
    free(recs);
    send_json(fd, 200, &d);
    ds_free(&d);
}

static int kind_from_json(const jval_t *kv) {
    if (!kv) return -1;
    const char *s = json_str(kv);
    if (s) {
        if (strcmp(s, "net") == 0) return CFG_CHANGE_NET;
        if (strcmp(s, "store") == 0) return CFG_CHANGE_STORE;
        if (strcmp(s, "mixed") == 0) return CFG_CHANGE_MIXED;
        return -1;
    }
    if (kv->type == J_NUM) {
        int k = (int)kv->number;
        if (k >= CFG_CHANGE_NET && k <= CFG_CHANGE_MIXED) return k;
    }
    return -1;
}

static void handle_post_change(int fd, cfg_system_t *sys, const char *body, size_t blen) {
    jval_t *root = json_parse(body, blen);
    if (!root || root->type != J_OBJ) {
        if (root) json_free(root);
        dstr_t d; ds_init(&d);
        ds_append(&d, "{\"ok\":false,\"error\":\"body must be a JSON object\"}");
        send_json(fd, 400, &d); ds_free(&d);
        return;
    }
    int kind = kind_from_json(json_obj_get(root, "kind"));
    const jval_t *neto = json_obj_get(root, "net");
    const jval_t *storeo = json_obj_get(root, "store");
    char *netj = (neto && neto->type == J_OBJ) ? json_dump(neto) : NULL;
    char *storej = (storeo && storeo->type == J_OBJ) ? json_dump(storeo) : NULL;

    cfg_change_req_t req;
    memset(&req, 0, sizeof req);
    req.kind = kind;
    req.net_json = netj;
    req.store_json = storej;

    cfg_change_result_t res;
    int rc = kind > 0 ? cfg_change_submit(sys, &req, &res) : -1;

    free(netj);
    free(storej);
    json_free(root);

    dstr_t d; ds_init(&d);
    if (rc == 0) {
        ds_append(&d, "{\"ok\":true,");
        ds_appendf(&d, "\"change_id\":%lld,\"log_seq\":%lld,",
                   (long long)res.request_id, (long long)res.log_seq);
        ds_appendf(&d, "\"net_applied\":%d,\"store_applied\":%d,\"wait_ns\":%lld,",
                   res.net_applied, res.store_applied, (long long)res.wait_ns);
        ds_append(&d, "\"message\":");
        /* message 为受控 ASCII，仍走转义 */
        FILE *tmp = tmpfile();
        if (tmp) { json_write_escaped(tmp, res.message); rewind(tmp);
            char eb[512]; size_t r = fread(eb, 1, sizeof eb - 1, tmp); eb[r] = 0;
            ds_append(&d, eb); fclose(tmp); }
        else ds_append(&d, "\"\"");
        ds_append(&d, "}");
        send_json(fd, 200, &d);
    } else {
        ds_append(&d, "{\"ok\":false,\"error\":");
        FILE *tmp = tmpfile();
        if (tmp) { json_write_escaped(tmp, res.message[0] ? res.message : "change rejected");
            rewind(tmp); char eb[512]; size_t r = fread(eb, 1, sizeof eb - 1, tmp); eb[r] = 0;
            ds_append(&d, eb); fclose(tmp); }
        else ds_append(&d, "\"change rejected\"");
        ds_append(&d, "}");
        send_json(fd, 400, &d);
    }
    ds_free(&d);
}

static void handle_index(int fd, const char *web_dir) {
    char path[700];
    snprintf(path, sizeof path, "%s/index.html", web_dir ? web_dir : "web");
    FILE *f = fopen(path, "rb");
    if (!f) {
        const char *msg = "{\"error\":\"frontend index not found\"}";
        send_response(fd, 404, "Not Found", "application/json", msg, strlen(msg));
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 2 * 1024 * 1024) { fclose(f);
        const char *msg = "{\"error\":\"index too large\"}";
        send_response(fd, 500, "Internal Server Error", "application/json", msg, strlen(msg));
        return;
    }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f);
        const char *msg = "{\"error\":\"oom\"}";
        send_response(fd, 500, "Internal Server Error", "application/json", msg, strlen(msg));
        return;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;
    send_response(fd, 200, "OK", "text/html", buf, rd);
    free(buf);
}

/* ---------- 连接处理 ---------- */

struct conn_arg {
    int fd;
    httpsrv_t *srv;
};

static void *conn_main(void *arg) {
    struct conn_arg *ca = arg;
    int fd = ca->fd;
    httpsrv_t *srv = ca->srv;
    free(ca);

    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    /* 读请求头+体（上限 1 MiB）。 */
    size_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    int header_end = -1;
    long content_length = 0;
    for (;;) {
        if (len + 1 > cap) {
            cap *= 2;
            if (cap > 1 << 20) break;
            char *nb = realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
        ssize_t n = recv(fd, buf + len, cap - len - 1, 0);
        if (n <= 0) break;
        len += (size_t)n;
        buf[len] = 0;
        if (header_end < 0) {
            char *sep = strstr(buf, "\r\n\r\n");
            if (sep) {
                header_end = (int)(sep - buf) + 4;
                /* 解析 Content-Length */
                char *cl = strcasestr(buf, "content-length:");
                if (cl) content_length = atol(cl + 15);
                if (content_length < 0 || content_length > (1 << 20)) content_length = 1 << 20;
            }
        }
        if (header_end >= 0 && (long)len >= header_end + content_length) break;
    }

    if (header_end >= 0 && len > 0) {
        /* 请求行 */
        char method[16] = {0}, target[1024] = {0}, version[16] = {0};
        sscanf(buf, "%15s %1023s %15s", method, target, version);
        char path[1024];
        snprintf(path, sizeof path, "%s", target);
        char *q = strchr(path, '?');
        if (q) *q = 0;

        const char *body = buf + header_end;
        size_t body_len = (content_length > 0) ? (size_t)content_length : 0;
        if (body_len > len - (size_t)header_end) body_len = len - (size_t)header_end;

        if (strcmp(method, "GET") == 0 && strcmp(path, "/api/health") == 0) {
            handle_health(fd);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/config") == 0) {
            handle_config(fd, srv->sys);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/changes") == 0) {
            handle_changes_list(fd, srv->sys);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/changes") == 0) {
            handle_post_change(fd, srv->sys, body, body_len);
        } else if (strcmp(method, "GET") == 0 &&
                   (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)) {
            handle_index(fd, srv->web_dir);
        } else {
            const char *msg = "{\"error\":\"not found\"}";
            send_response(fd, 404, "Not Found", "application/json", msg, strlen(msg));
        }
    }

    free(buf);
    close(fd);

    pthread_mutex_lock(&srv->conn_mu);
    srv->active_conns--;
    pthread_cond_signal(&srv->conn_cv);
    pthread_mutex_unlock(&srv->conn_mu);
    return NULL;
}

static void *accept_main(void *arg) {
    httpsrv_t *srv = arg;
    struct pollfd pfd;
    pfd.fd = srv->listen_fd;
    pfd.events = POLLIN;
    while (!srv->stop) {
        int pr = poll(&pfd, 1, 200);
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) continue;
        int cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            if (srv->stop) break;
            continue;
        }
        struct conn_arg *ca = malloc(sizeof(*ca));
        if (!ca) { close(cfd); continue; }
        ca->fd = cfd;
        ca->srv = srv;

        pthread_mutex_lock(&srv->conn_mu);
        srv->active_conns++;
        pthread_mutex_unlock(&srv->conn_mu);

        pthread_t th;
        if (pthread_create(&th, NULL, conn_main, ca) != 0) {
            free(ca);
            close(cfd);
            pthread_mutex_lock(&srv->conn_mu);
            srv->active_conns--;
            pthread_cond_signal(&srv->conn_cv);
            pthread_mutex_unlock(&srv->conn_mu);
            continue;
        }
        pthread_detach(th);
    }
    return NULL;
}

int httpsrv_start(httpsrv_t *srv, cfg_system_t *sys, const char *web_dir,
                  const char *host, int port) {
    memset(srv, 0, sizeof(*srv));
    srv->sys = sys;
    snprintf(srv->web_dir, sizeof srv->web_dir, "%s", web_dir ? web_dir : "web");
    pthread_mutex_init(&srv->conn_mu, NULL);
    pthread_cond_init(&srv->conn_cv, NULL);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) return -1;
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (host && strcmp(host, "0.0.0.0") != 0) {
        if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
            close(lfd); return -1;
        }
    } else {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(lfd); return -1;
    }
    if (listen(lfd, 32) != 0) { close(lfd); return -1; }

    int fl = fcntl(lfd, F_GETFL, 0);
    fcntl(lfd, F_SETFL, fl | O_NONBLOCK);

    struct sockaddr_in bound;
    socklen_t blen = sizeof bound;
    if (getsockname(lfd, (struct sockaddr *)&bound, &blen) == 0)
        srv->port = ntohs(bound.sin_port);
    srv->listen_fd = lfd;

    if (pthread_create(&srv->accept_th, NULL, accept_main, srv) != 0) {
        close(lfd);
        pthread_mutex_destroy(&srv->conn_mu);
        pthread_cond_destroy(&srv->conn_cv);
        return -1;
    }
    srv->accept_started = 1;
    return 0;
}

void httpsrv_stop(httpsrv_t *srv) {
    if (!srv || !srv->accept_started) return;
    srv->stop = 1;
    pthread_join(srv->accept_th, NULL);
    if (srv->listen_fd >= 0) { close(srv->listen_fd); srv->listen_fd = -1; }

    /* 等待在途连接收尾（本地请求毫秒级）。 */
    pthread_mutex_lock(&srv->conn_mu);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 3;
    while (srv->active_conns > 0) {
        if (pthread_cond_timedwait(&srv->conn_cv, &srv->conn_mu, &ts) != 0) break;
    }
    pthread_mutex_unlock(&srv->conn_mu);

    pthread_cond_destroy(&srv->conn_cv);
    pthread_mutex_destroy(&srv->conn_mu);
    srv->accept_started = 0;
}
