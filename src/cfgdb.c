#include "cfgdb.h"
#include "minjson.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>
#include <assert.h>

long long cfg_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static int ensure_dir(const char *dir) {
    if (mkdir(dir, 0755) == 0) return 0;
    if (errno == EEXIST) return 0;
    return -1;
}

static const char *cfg_table(int kind) {
    if (kind == CFG_KIND_STORE) return "config_store";
    return "config_net";
}

int cfgdb_open(cfgdb_t *db, const char *dir) {
    memset(db, 0, sizeof(*db));
    snprintf(db->dir, sizeof db->dir, "%s", dir);
    if (ensure_dir(dir) != 0) return -1;
    snprintf(db->path, sizeof db->path, "%s/cfg.db", dir);
    pthread_mutex_init(&db->mu, NULL);

    int rc = sqlite3_open_v2(db->path, &db->conn,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK) {
        if (db->conn) sqlite3_close(db->conn);
        pthread_mutex_destroy(&db->mu);
        return -1;
    }
    sqlite3_busy_timeout(db->conn, 5000);
    sqlite3_exec(db->conn, "PRAGMA journal_mode=WAL;", NULL, NULL, NULL);
    sqlite3_exec(db->conn, "PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);

    const char *schema =
        "CREATE TABLE IF NOT EXISTS config_net ("
        "  key TEXT PRIMARY KEY, value TEXT NOT NULL,"
        "  updated_at_ms INTEGER NOT NULL, version INTEGER NOT NULL DEFAULT 1);"
        "CREATE TABLE IF NOT EXISTS config_store ("
        "  key TEXT PRIMARY KEY, value TEXT NOT NULL,"
        "  updated_at_ms INTEGER NOT NULL, version INTEGER NOT NULL DEFAULT 1);"
        "CREATE TABLE IF NOT EXISTS change_requests ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  kind INTEGER NOT NULL,"
        "  net_payload TEXT,"
        "  store_payload TEXT,"
        "  status TEXT NOT NULL DEFAULT 'PENDING',"
        "  created_at_ms INTEGER NOT NULL,"
        "  applied_at_ms INTEGER);";
    char *err = NULL;
    if (sqlite3_exec(db->conn, schema, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "cfgdb schema: %s\n", err ? err : "?");
        sqlite3_free(err);
        sqlite3_close(db->conn);
        pthread_mutex_destroy(&db->mu);
        db->conn = NULL;
        return -1;
    }

    /* 播种默认配置（幂等）。 */
    long long now = cfg_now_ms();
    struct { const char *k, *v; } net_seed[] = {
        {"listen_port", "8080"}, {"bind_addr", "127.0.0.1"}, {"max_conn", "1024"}
    };
    struct { const char *k, *v; } store_seed[] = {
        {"data_dir", "/var/lib/cfgstore"}, {"fsync", "1"}, {"cache_mb", "64"}
    };
    sqlite3_stmt *st = NULL;
    const char *seed_sql =
        "INSERT OR IGNORE INTO %s(key,value,updated_at_ms,version) VALUES(?,?,?,1)";
    char sql[256];
    for (size_t i = 0; i < sizeof net_seed / sizeof net_seed[0]; i++) {
        snprintf(sql, sizeof sql, seed_sql, "config_net");
        if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) != SQLITE_OK) break;
        sqlite3_bind_text(st, 1, net_seed[i].k, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, net_seed[i].v, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, now);
        sqlite3_step(st);
        sqlite3_finalize(st);
        st = NULL;
    }
    for (size_t i = 0; i < sizeof store_seed / sizeof store_seed[0]; i++) {
        snprintf(sql, sizeof sql, seed_sql, "config_store");
        if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) != SQLITE_OK) break;
        sqlite3_bind_text(st, 1, store_seed[i].k, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, store_seed[i].v, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, now);
        sqlite3_step(st);
        sqlite3_finalize(st);
        st = NULL;
    }
    return 0;
}

void cfgdb_close(cfgdb_t *db) {
    if (!db) return;
    if (db->conn) {
        sqlite3_close(db->conn);
        db->conn = NULL;
    }
    pthread_mutex_destroy(&db->mu);
}

long long cfgdb_insert_request(cfgdb_t *db, int kind,
                               const char *net_json, const char *store_json) {
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    const char *sql =
        "INSERT INTO change_requests(kind,net_payload,store_payload,status,created_at_ms)"
        " VALUES(?,?,?,'PENDING',?)";
    long long id = -1;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, kind);
        sqlite3_bind_text(st, 2, net_json ? net_json : NULL, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, store_json ? store_json : NULL, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 4, cfg_now_ms());
        if (sqlite3_step(st) == SQLITE_DONE) id = sqlite3_last_insert_rowid(db->conn);
    }
    sqlite3_finalize(st);
    pthread_mutex_unlock(&db->mu);
    return id;
}

int cfgdb_get_request(cfgdb_t *db, long long id, cfg_request_row_t *row) {
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    const char *sql =
        "SELECT id,kind,COALESCE(net_payload,''),COALESCE(store_payload,''),"
        "status,created_at_ms,COALESCE(applied_at_ms,0) FROM change_requests WHERE id=?";
    int rc = -1;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            memset(row, 0, sizeof(*row));
            row->id = sqlite3_column_int64(st, 0);
            row->kind = sqlite3_column_int(st, 1);
            snprintf(row->net_payload, sizeof row->net_payload, "%s",
                     (const char *)sqlite3_column_text(st, 2));
            snprintf(row->store_payload, sizeof row->store_payload, "%s",
                     (const char *)sqlite3_column_text(st, 3));
            snprintf(row->status, sizeof row->status, "%s",
                     (const char *)sqlite3_column_text(st, 4));
            row->created_at_ms = sqlite3_column_int64(st, 5);
            row->applied_at_ms = sqlite3_column_int64(st, 6);
            rc = 0;
        }
    }
    sqlite3_finalize(st);
    pthread_mutex_unlock(&db->mu);
    return rc;
}

int cfgdb_mark_request(cfgdb_t *db, long long id, const char *status) {
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    const char *sql = "UPDATE change_requests SET status=?, applied_at_ms=? WHERE id=?";
    int rc = -1;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, status, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, cfg_now_ms());
        sqlite3_bind_int64(st, 3, id);
        rc = (sqlite3_step(st) == SQLITE_DONE) ? 0 : -1;
    }
    sqlite3_finalize(st);
    pthread_mutex_unlock(&db->mu);
    return rc;
}

static const char *kv_string(const jval_t *v, char *numbuf, size_t n) {
    if (!v) return "";
    if (v->type == J_STR) return v->str ? v->str : "";
    if (v->type == J_NUM) { snprintf(numbuf, n, "%g", v->number); return numbuf; }
    if (v->type == J_BOOL) return v->boolean ? "1" : "0";
    return "";
}

int cfgdb_apply_kv(cfgdb_t *db, int kind, const jval_t *obj) {
    if (!obj || obj->type != J_OBJ) return -1;
    const char *table = cfg_table(kind);

    pthread_mutex_lock(&db->mu);
    int rc = -1;
    do {
        sqlite3_exec(db->conn, "BEGIN", NULL, NULL, NULL);
        char sql[300];
        snprintf(sql, sizeof sql,
                 "INSERT INTO %s(key,value,updated_at_ms,version) VALUES(?,?,?,1)"
                 " ON CONFLICT(key) DO UPDATE SET value=excluded.value,"
                 " updated_at_ms=excluded.updated_at_ms,"
                 " version=%s.version+1", table, table);
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) != SQLITE_OK) break;
        long long now = cfg_now_ms();
        int ok = 1;
        char numbuf[64];
        for (size_t i = 0; i < obj->npairs; i++) {
            const char *k = obj->pairs[i].key;
            const char *v = kv_string(obj->pairs[i].val, numbuf, sizeof numbuf);
            sqlite3_bind_text(st, 1, k, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, v, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, now);
            if (sqlite3_step(st) != SQLITE_DONE) { ok = 0; break; }
            sqlite3_reset(st);
            sqlite3_clear_bindings(st);
        }
        sqlite3_finalize(st);
        if (!ok) { sqlite3_exec(db->conn, "ROLLBACK", NULL, NULL, NULL); break; }
        if (sqlite3_exec(db->conn, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) break;
        rc = 0;
    } while (0);
    pthread_mutex_unlock(&db->mu);
    return rc;
}

/* 有界拼接缓冲 */
typedef struct {
    char *buf;
    size_t cap, off;
} abuf_t;

static void ab_printf(abuf_t *a, const char *fmt, ...) {
    if (a->off >= a->cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(a->buf + a->off, a->cap - a->off, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= a->cap - a->off) a->off = a->cap - 1;
    else a->off += (size_t)n;
}

static void ab_json_string(abuf_t *a, const char *s) {
    if (a->off >= a->cap - 2) return;
    a->buf[a->off++] = '"';
    for (const unsigned char *p = (const unsigned char *)s; *p && a->off < a->cap - 2; p++) {
        char esc[8];
        const char *rep = NULL;
        switch (*p) {
            case '"': rep = "\\\""; break;
            case '\\': rep = "\\\\"; break;
            case '\n': rep = "\\n"; break;
            case '\r': rep = "\\r"; break;
            case '\t': rep = "\\t"; break;
            default:
                if (*p < 0x20) { snprintf(esc, sizeof esc, "\\u%04x", *p); rep = esc; }
                else { a->buf[a->off++] = (char)*p; continue; }
        }
        size_t len = strlen(rep);
        if (a->off + len + 1 >= a->cap) break;
        memcpy(a->buf + a->off, rep, len);
        a->off += len;
    }
    if (a->off < a->cap - 1) a->buf[a->off++] = '"';
    a->buf[a->off] = 0;
}

int cfgdb_config_object_json(cfgdb_t *db, int kind, char *out, size_t n) {
    if (n == 0) return -1;
    out[0] = 0;
    abuf_t a = { out, n, 0 };
    ab_printf(&a, "{");

    pthread_mutex_lock(&db->mu);
    char sql[160];
    snprintf(sql, sizeof sql, "SELECT key,value FROM %s ORDER BY key", cfg_table(kind));
    sqlite3_stmt *st = NULL;
    int first = 1;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            if (!first) ab_printf(&a, ",");
            first = 0;
            ab_json_string(&a, (const char *)sqlite3_column_text(st, 0));
            ab_printf(&a, ":");
            ab_json_string(&a, (const char *)sqlite3_column_text(st, 1));
        }
    }
    sqlite3_finalize(st);
    pthread_mutex_unlock(&db->mu);
    ab_printf(&a, "}");
    return 0;
}

int cfgdb_recent_requests_json(cfgdb_t *db, int limit, char *out, size_t n) {
    if (n == 0) return -1;
    out[0] = 0;
    abuf_t a = { out, n, 0 };
    ab_printf(&a, "[");
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    const char *sql =
        "SELECT id,kind,status,created_at_ms,COALESCE(applied_at_ms,0)"
        " FROM change_requests ORDER BY id DESC LIMIT ?";
    int first = 1;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, limit > 0 ? limit : 50);
        while (sqlite3_step(st) == SQLITE_ROW) {
            if (!first) ab_printf(&a, ",");
            first = 0;
            ab_printf(&a,
                      "{\"id\":%lld,\"kind\":%d,\"status\":",
                      sqlite3_column_int64(st, 0), sqlite3_column_int(st, 1));
            ab_json_string(&a, (const char *)sqlite3_column_text(st, 2));
            ab_printf(&a, ",\"created_at_ms\":%lld,\"applied_at_ms\":%lld}",
                      sqlite3_column_int64(st, 3), sqlite3_column_int64(st, 4));
        }
    }
    sqlite3_finalize(st);
    pthread_mutex_unlock(&db->mu);
    ab_printf(&a, "]");
    return 0;
}
