/*
 * sigservice：信号处理器改造后的完整服务。
 *
 * 进程内角色划分：
 *   信号处理器（sigctx.c/sigring.c）：一次自增 + 无锁入队，异步信号安全。
 *   信号发生线程：按前端配置的频率 raise(SIGUSR1)。
 *   HTTP 线程：频率回显、状态查询、故障注入（暂停主循环 drain）。
 *   主循环（本文件）：drain 环形缓冲，snprintf 格式化、互斥写日志、
 *                     批量事务写 sqlite——全部非异步安全操作都在这里。
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <sqlite3.h>

#include "sigctx.h"
#include "sigring.h"

#define BATCH_MAX        256
#define HTTP_BUF         4096
#define GEN_THREADS      4
#define STATS_PERIOD_NS  1000000000ull
#define IDLE_SLEEP_NS    200000ull

static atomic_int      g_stop;
static atomic_long     g_freq_hz;
static atomic_llong    g_pause_until_ns; /* 故障注入：drain 暂停到该单调时刻 */

struct service {
    pthread_mutex_t log_lock;
    int             log_fd;
    sqlite3        *db;
    sqlite3_stmt   *ins_ev;
    uint64_t        start_ns;

    /* 1 秒刷新一次的统计缓存，HTTP 线程无锁读取 */
    atomic_ullong   cache_total;
    atomic_ullong   cache_consumed;
    atomic_ullong   cache_dropped;
    atomic_ullong   cache_fill;
    atomic_uint     cache_p50, cache_p90, cache_p99, cache_p999;
    atomic_ullong   cache_mean_ns;
    atomic_ullong   cache_drop_mean_ns;
    uint32_t        ring_cap;
    uint64_t        tsc_hz;
    int             port;
};
static struct service g_svc;

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t wall_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* ---------------- sqlite ---------------- */

static void db_exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "sqlite: %s: %s\n", sql, err ? err : "?");
        sqlite3_free(err);
        exit(1);
    }
}

static void db_open(struct service *s, const char *path) {
    if (sqlite3_open(path, &s->db) != SQLITE_OK) {
        fprintf(stderr, "cannot open db %s: %s\n", path, sqlite3_errmsg(s->db));
        exit(1);
    }
    db_exec(s->db, "PRAGMA journal_mode=WAL;");
    db_exec(s->db, "PRAGMA synchronous=NORMAL;");
    db_exec(s->db, "PRAGMA temp_store=MEMORY;");
    db_exec(s->db,
        "CREATE TABLE IF NOT EXISTS signal_events("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "ts_ns INTEGER NOT NULL,"
        "signo INTEGER NOT NULL, code INTEGER,"
        "sender_pid INTEGER, sender_uid INTEGER,"
        "fault_addr TEXT, tsc_enter INTEGER, tsc_leave INTEGER,"
        "handler_ns INTEGER);");
    db_exec(s->db,
        "CREATE TABLE IF NOT EXISTS freq_config("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "ts_ns INTEGER NOT NULL, freq_hz INTEGER NOT NULL, source TEXT);");
    db_exec(s->db,
        "CREATE TABLE IF NOT EXISTS heartbeat("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "ts_ns INTEGER NOT NULL, total INTEGER, consumed INTEGER,"
        "dropped INTEGER, fill INTEGER, cap INTEGER);");
    db_exec(s->db,
        "CREATE TABLE IF NOT EXISTS run_meta(key TEXT PRIMARY KEY, value TEXT);");

    if (sqlite3_prepare_v2(s->db,
            "INSERT INTO signal_events(ts_ns,signo,code,sender_pid,"
            "sender_uid,fault_addr,tsc_enter,tsc_leave,handler_ns)"
            "VALUES(?,?,?,?,?,?,?,?,?)", -1, &s->ins_ev, NULL) != SQLITE_OK) {
        fprintf(stderr, "prepare: %s\n", sqlite3_errmsg(s->db));
        exit(1);
    }
}

static void db_record_freq(long freq, const char *source) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(g_svc.db,
            "INSERT INTO freq_config(ts_ns,freq_hz,source) VALUES(?,?,?)",
            -1, &st, NULL) != SQLITE_OK) return;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)wall_ns());
    sqlite3_bind_int64(st, 2, freq);
    sqlite3_bind_text(st, 3, source, -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);
}

/* ---------------- 信号发生线程 ---------------- */

static void *gen_thread(void *arg) {
    long idx = (long)arg;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    /* 错开各线程的首次发送时刻 */
    next.tv_nsec += (long)(idx * 1000000);
    if (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }

    while (!atomic_load(&g_stop)) {
        long freq = atomic_load(&g_freq_hz);
        if (freq <= 0) {
            struct timespec sl = {0, 1000000};
            nanosleep(&sl, NULL);
            clock_gettime(CLOCK_MONOTONIC, &next);
            continue;
        }
        long per = freq / GEN_THREADS;
        if (per < 1) per = 1;
        raise(SIGUSR1); /* 投递到本进程，处理器异步安全 */

        uint64_t interval = 1000000000ull / (uint64_t)per;
        uint64_t cur = (uint64_t)next.tv_sec * 1000000000ull
                     + (uint64_t)next.tv_nsec + interval;
        next.tv_sec = (time_t)(cur / 1000000000ull);
        next.tv_nsec = (long)(cur % 1000000000ull);
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    return NULL;
}

/* ---------------- HTTP 接口 ---------------- */

static void http_reply(int fd, int code, const char *body) {
    char hdr[256];
    int n = snprintf(hdr, sizeof hdr,
        "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n\r\n",
        code, code == 200 ? "OK" : "Bad Request", strlen(body));
    /* write 在 HTTP 线程，普通上下文，允许 */
    if (write(fd, hdr, (size_t)n) < 0) return;
    if (write(fd, body, strlen(body)) < 0) return;
}

static long parse_freq_body(const char *body) {
    /* 同时兼容 {"freq_hz":123} 与 freq_hz=123；定位到键名后跳过键名整体 */
    const char *p = strstr(body, "freq_hz");
    if (!p) return -1;
    p += 8; /* 跳过 "freq_hz" 本身，下面只允许分隔符，数字不能紧邻 */
    while (*p == '"' || *p == ' ' || *p == ':' || *p == '=' || *p == '\t') p++;
    if (*p < '0' || *p > '9') return -1;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p || v < 0) return -1;
    return v;
}

static void send_status(int fd) {
    struct service *s = &g_svc;
    char body[1024];
    uint64_t total = atomic_load(&s->cache_total);
    uint64_t consumed = atomic_load(&s->cache_consumed);
    uint64_t dropped = atomic_load(&s->cache_dropped);
    uint64_t fill = atomic_load(&s->cache_fill);
    int n = snprintf(body, sizeof body,
        "{\"total\":%llu,\"consumed\":%llu,\"dropped\":%llu,"
        "\"in_flight\":%llu,\"accounted\":%llu,\"cap\":%u,"
        "\"freq_hz\":%ld,\"p50_ns\":%u,\"p90_ns\":%u,\"p99_ns\":%u,"
        "\"p999_ns\":%u,\"mean_handler_ns\":%llu,"
        "\"drop_mean_ns\":%llu,\"tsc_hz\":%llu,\"uptime_s\":%llu,"
        "\"drain_paused\":%d}\n",
        (unsigned long long)total, (unsigned long long)consumed,
        (unsigned long long)dropped, (unsigned long long)fill,
        (unsigned long long)(consumed + dropped + fill),
        s->ring_cap, (long)atomic_load(&g_freq_hz),
        atomic_load(&s->cache_p50), atomic_load(&s->cache_p90),
        atomic_load(&s->cache_p99), atomic_load(&s->cache_p999),
        (unsigned long long)atomic_load(&s->cache_mean_ns),
        (unsigned long long)atomic_load(&s->cache_drop_mean_ns),
        (unsigned long long)s->tsc_hz,
        (unsigned long long)((mono_ns() - s->start_ns) / 1000000000ull),
        (int)(mono_ns() < (uint64_t)atomic_load(&g_pause_until_ns)));
    http_reply(fd, 200, n > 0 ? body : "{}");
}

static void *http_thread(void *arg) {
    struct service *s = arg;
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct timeval tv = {0, 200000};
    setsockopt(lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)s->port);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        perror("bind"); exit(1);
    }
    listen(lfd, 16);

    char buf[HTTP_BUF];
    while (!atomic_load(&g_stop)) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) continue;

        /*
         * 读到完整请求：HTTP 头以 \r\n\r\n 结束，body 长度由
         * Content-Length 给出。TCP 不保证一次 read 拿到整包，
         * 压测下尤其常见，必须循环读满，否则 body 解析会偶发失败。
         */
        size_t used = 0;
        ssize_t rn;
        char *header_end = NULL;
        while (used < HTTP_BUF - 1) {
            rn = read(cfd, buf + used, HTTP_BUF - 1 - used);
            if (rn <= 0) break;
            used += (size_t)rn;
            buf[used] = '\0';
            header_end = strstr(buf, "\r\n\r\n");
            if (header_end) break;
        }
        if (used == 0) { close(cfd); continue; }
        buf[used] = '\0';
        if (!header_end) {
            http_reply(cfd, 400, "{\"error\":\"partial request\"}\n");
            close(cfd); continue;
        }

        long content_len = 0;
        char *cl = strcasestr(buf, "content-length:");
        if (cl) content_len = strtol(cl + 15, NULL, 10);
        size_t have_body = (size_t)(header_end + 4 - buf);
        /* 补齐 body 到 Content-Length */
        while (content_len > 0 &&
               used - have_body < (size_t)content_len && used < HTTP_BUF - 1) {
            rn = read(cfd, buf + used, HTTP_BUF - 1 - used);
            if (rn <= 0) break;
            used += (size_t)rn;
            buf[used] = '\0';
        }
        header_end = strstr(buf, "\r\n\r\n");
        const char *raw_body = header_end ? header_end + 4 : "";

        char method[8], path[128];
        /* 只在请求行（首个 \r\n 之前）内按空格切分 method 与 path */
        const char *line_end = strstr(buf, "\r\n");
        size_t line_len = line_end ? (size_t)(line_end - buf) : strlen(buf);
        const char *sp = memchr(buf, ' ', line_len);
        if (!sp) {
            http_reply(cfd, 400, "{\"error\":\"bad request line\"}\n");
            close(cfd); continue;
        }
        size_t mlen = (size_t)(sp - buf);
        if (mlen >= sizeof method) mlen = sizeof method - 1;
        memcpy(method, buf, mlen);
        method[mlen] = '\0';

        const char *path_start = sp + 1;
        size_t remain = line_len - (size_t)(path_start - buf);
        const char *sp2 = memchr(path_start, ' ', remain);
        size_t plen = sp2 ? (size_t)(sp2 - path_start) : remain;
        if (plen >= sizeof path) plen = sizeof path - 1;
        memcpy(path, path_start, plen);
        path[plen] = '\0';

        /* 分离 path 与 query string */
        char *qmark = strchr(path, '?');
        if (qmark) *qmark = '\0';
        const char *query = qmark ? qmark + 1 : "";

        if (strcmp(method, "GET") == 0 && strcmp(path, "/health") == 0) {
            http_reply(cfd, 200, "{\"status\":\"ok\"}\n");
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/status") == 0) {
            send_status(cfd);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/freq") == 0) {
            char b[128];
            snprintf(b, sizeof b, "{\"freq_hz\":%ld}\n",
                     (long)atomic_load(&g_freq_hz));
            http_reply(cfd, 200, b);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/freq") == 0) {
            long f = parse_freq_body(raw_body);
            if (f < 0) {
                http_reply(cfd, 400, "{\"error\":\"need freq_hz>=0\"}\n");
            } else {
                atomic_store(&g_freq_hz, f);
                db_record_freq(f, "http");
                char b[160];
                snprintf(b, sizeof b,
                    "{\"echo\":true,\"freq_hz\":%ld,\"persisted\":\"freq_config\"}\n",
                    f);
                http_reply(cfd, 200, b);
            }
        } else if ((strcmp(method, "POST") == 0 ||
                    strcmp(method, "GET") == 0) &&
                   strcmp(path, "/fault/drain_pause") == 0) {
            long secs = 2;
            /* query 形如 secs=2；兼容也接受 drain_pause?secs=2 */
            const char *q = strstr(query, "secs=");
            if (q) secs = strtol(q + 5, NULL, 10);
            if (secs < 1 || secs > 30) secs = 2;
            atomic_store(&g_pause_until_ns,
                         (long long)(mono_ns() + (uint64_t)secs * 1000000000ull));
            char b[128];
            snprintf(b, sizeof b, "{\"drain_paused_for_s\":%ld}\n", secs);
            http_reply(cfd, 200, b);
        } else {
            http_reply(cfd, 400, "{\"error\":\"unknown route\"}\n");
        }
        close(cfd);
    }
    close(lfd);
    return NULL;
}

/* ---------------- 主循环：消费 + 格式化 + 落库 ---------------- */

static void refresh_stats(struct service *s, sigring_t *r) {
    sigring_snapshot_t snap;
    sigring_snapshot(r, &snap);
    atomic_store(&s->cache_total, snap.total);
    atomic_store(&s->cache_consumed, snap.consumed);
    atomic_store(&s->cache_dropped, snap.dropped);
    atomic_store(&s->cache_fill, snap.fill);
    atomic_store(&s->cache_p50, sigring_percentile_ns(r, 500));
    atomic_store(&s->cache_p90, sigring_percentile_ns(r, 900));
    atomic_store(&s->cache_p99, sigring_percentile_ns(r, 990));
    atomic_store(&s->cache_p999, sigring_percentile_ns(r, 999));
    if (snap.consumed > 0)
        atomic_store(&s->cache_mean_ns,
            sigring_cycles_to_ns(r, snap.cyc_sum / snap.consumed));
    if (snap.dropped > 0)
        atomic_store(&s->cache_drop_mean_ns,
            sigring_cycles_to_ns(r, snap.drop_cycles_sum / snap.dropped));

    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(s->db,
            "INSERT INTO heartbeat(ts_ns,total,consumed,dropped,fill,cap)"
            " VALUES(?,?,?,?,?,?)", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, (sqlite3_int64)wall_ns());
        sqlite3_bind_int64(st, 2, (sqlite3_int64)snap.total);
        sqlite3_bind_int64(st, 3, (sqlite3_int64)snap.consumed);
        sqlite3_bind_int64(st, 4, (sqlite3_int64)snap.dropped);
        sqlite3_bind_int64(st, 5, (sqlite3_int64)snap.fill);
        sqlite3_bind_int64(st, 6, (sqlite3_int64)snap.cap);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

static void consume_batch(struct service *s, sigring_t *r,
                          sig_event_t *ev, size_t n, char *logbuf) {
    size_t off = 0;
    sqlite3_exec(s->db, "BEGIN", NULL, NULL, NULL);
    for (size_t i = 0; i < n; i++) {
        sigring_record_latency(r, &ev[i]);
        uint64_t handler_ns =
            sigring_cycles_to_ns(r, ev[i].tsc_leave - ev[i].tsc_enter);
        char addrbuf[32];
        snprintf(addrbuf, sizeof addrbuf, "%p", ev[i].fault_addr);

        /* 格式化只发生在主循环；处理器里没有 snprintf */
        off += (size_t)snprintf(logbuf + off, 4096 - off,
            "%llu signo=%d code=%d pid=%d uid=%d addr=%s handler_ns=%llu\n",
            (unsigned long long)wall_ns(), ev[i].signo, ev[i].code,
            (int)ev[i].sender_pid, (int)ev[i].sender_uid,
            addrbuf, (unsigned long long)handler_ns);

        sqlite3_reset(s->ins_ev);
        sqlite3_bind_int64(s->ins_ev, 1, (sqlite3_int64)wall_ns());
        sqlite3_bind_int(s->ins_ev, 2, ev[i].signo);
        sqlite3_bind_int(s->ins_ev, 3, ev[i].code);
        sqlite3_bind_int(s->ins_ev, 4, (int)ev[i].sender_pid);
        sqlite3_bind_int(s->ins_ev, 5, (int)ev[i].sender_uid);
        sqlite3_bind_text(s->ins_ev, 6, addrbuf, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(s->ins_ev, 7, (sqlite3_int64)ev[i].tsc_enter);
        sqlite3_bind_int64(s->ins_ev, 8, (sqlite3_int64)ev[i].tsc_leave);
        sqlite3_bind_int64(s->ins_ev, 9, (sqlite3_int64)handler_ns);
        if (sqlite3_step(s->ins_ev) != SQLITE_DONE) {
            fprintf(stderr, "insert event failed: %s\n",
                    sqlite3_errmsg(s->db));
        }
        if (off > 3072) { /* 日志缓冲接近上限先冲刷 */
            pthread_mutex_lock(&s->log_lock);
            if (write(s->log_fd, logbuf, off) < 0) { /* 失败也不影响计数 */ }
            pthread_mutex_unlock(&s->log_lock);
            off = 0;
        }
    }
    sqlite3_exec(s->db, "COMMIT", NULL, NULL, NULL);
    if (off > 0) {
        pthread_mutex_lock(&s->log_lock);
        if (write(s->log_fd, logbuf, off) < 0) { }
        pthread_mutex_unlock(&s->log_lock);
    }
}

static void stop_handler(int sig) {
    (void)sig;
    /* 关停处理器：仅一次原子存储，同样保持异步信号安全 */
    atomic_store(&g_stop, 1);
}

static void usage(const char *prog) {
    fprintf(stderr,
        "usage: %s [--port 8080] [--ring 4096] [--db path] [--log path]\n",
        prog);
    exit(2);
}

int main(int argc, char **argv) {
    int port = 8080;
    uint32_t ring_cap = 4096;
    const char *db_path = "data/signals.db";
    const char *log_path = "data/events.log";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ring") && i + 1 < argc)
            ring_cap = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--db") && i + 1 < argc) db_path = argv[++i];
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) log_path = argv[++i];
        else usage(argv[0]);
    }

    pthread_mutex_init(&g_svc.log_lock, NULL);
    g_svc.port = port;
    g_svc.log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (g_svc.log_fd < 0) { perror("open log"); return 1; }

    sigctx_init(ring_cap);
    sigring_t *r = sigctx_ring();
    g_svc.ring_cap = r->cap;
    g_svc.tsc_hz = r->tsc_hz;
    install_counter();

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = stop_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    db_open(&g_svc, db_path);
    g_svc.start_ns = mono_ns();
    db_record_freq(0, "startup");
    char meta[128];
    snprintf(meta, sizeof meta, "%llu", (unsigned long long)g_svc.tsc_hz);
    sqlite3_exec(g_svc.db, "BEGIN", NULL, NULL, NULL);
    sqlite3_stmt *st;
    sqlite3_prepare_v2(g_svc.db,
        "INSERT OR REPLACE INTO run_meta(key,value) VALUES('tsc_hz',?)",
        -1, &st, NULL);
    sqlite3_bind_text(st, 1, meta, -1, SQLITE_TRANSIENT);
    sqlite3_step(st); sqlite3_finalize(st);
    sqlite3_prepare_v2(g_svc.db,
        "INSERT OR REPLACE INTO run_meta(key,value) VALUES('ring_cap',?)",
        -1, &st, NULL);
    snprintf(meta, sizeof meta, "%u", r->cap);
    sqlite3_bind_text(st, 1, meta, -1, SQLITE_TRANSIENT);
    sqlite3_step(st); sqlite3_finalize(st);
    sqlite3_exec(g_svc.db, "COMMIT", NULL, NULL, NULL);

    pthread_t gens[GEN_THREADS], http_tid;
    for (long i = 0; i < GEN_THREADS; i++)
        pthread_create(&gens[i], NULL, gen_thread, (void *)i);
    pthread_create(&http_tid, NULL, http_thread, &g_svc);

    sig_event_t batch[BATCH_MAX];
    char *logbuf = malloc(4096);
    if (!logbuf) return 1;
    uint64_t last_stats = mono_ns();

    while (!atomic_load(&g_stop)) {
        uint64_t now = mono_ns();

        /* 故障注入窗口内暂停消费，制造真实的缓冲积压与丢弃 */
        if (now < (uint64_t)atomic_load(&g_pause_until_ns)) {
            struct timespec sl = {0, 1000000};
            nanosleep(&sl, NULL);
        } else {
            size_t n = sigring_drain(r, batch, BATCH_MAX);
            if (n > 0) consume_batch(&g_svc, r, batch, n, logbuf);
            if (n == 0) {
                struct timespec sl = {0, IDLE_SLEEP_NS};
                nanosleep(&sl, NULL);
            }
        }

        if (mono_ns() - last_stats >= STATS_PERIOD_NS) {
            refresh_stats(&g_svc, r);
            last_stats = mono_ns();
        }
    }

    /* 关停：排空剩余事件后再落最后一份统计 */
    for (;;) {
        size_t n = sigring_drain(r, batch, BATCH_MAX);
        if (n == 0) break;
        consume_batch(&g_svc, r, batch, n, logbuf);
    }
    refresh_stats(&g_svc, r);

    for (int i = 0; i < GEN_THREADS; i++) pthread_join(gens[i], NULL);
    pthread_join(http_tid, NULL);
    sqlite3_finalize(g_svc.ins_ev);
    sqlite3_close(g_svc.db);
    close(g_svc.log_fd);
    free(logbuf);

    sigring_snapshot_t snap;
    sigring_snapshot(r, &snap);
    fprintf(stderr,
        "shutdown: total=%llu consumed=%llu dropped=%llu invariant=%s\n",
        (unsigned long long)snap.total,
        (unsigned long long)snap.consumed,
        (unsigned long long)snap.dropped,
        snap.total == snap.consumed + snap.dropped ? "OK" : "BROKEN");
    return 0;
}
