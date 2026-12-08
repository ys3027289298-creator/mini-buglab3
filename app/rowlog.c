#include "rowlog.h"

#include <sqlite3.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int64_t rowlog_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int rowlog_open(const char *path, void **db_out) {
    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(path, &db,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK) {
        if (db) {
            fprintf(stderr, "rowlog: open '%s' failed: %s\n", path, sqlite3_errmsg(db));
            sqlite3_close(db);
        }
        return -1;
    }
    sqlite3_busy_timeout(db, 5000);
    *db_out = db;
    return 0;
}

int rowlog_init(void *db_ptr) {
    sqlite3 *db = (sqlite3 *)db_ptr;
    const char *sql =
        "CREATE TABLE IF NOT EXISTS format_log ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  ts_ns INTEGER NOT NULL,"
        "  site TEXT NOT NULL,"
        "  rec_id INTEGER NOT NULL,"
        "  name TEXT NOT NULL,"
        "  score REAL NOT NULL,"
        "  cap INTEGER NOT NULL,"
        "  line_len INTEGER NOT NULL,"
        "  truncated INTEGER NOT NULL,"
        "  latency_ns INTEGER NOT NULL,"
        "  line TEXT NOT NULL"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_format_log_ts ON format_log(ts_ns);"
        "CREATE INDEX IF NOT EXISTS idx_format_log_site ON format_log(site);";
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "rowlog: init failed: %s\n", err ? err : "?");
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

void rowlog_close(void *db_ptr) {
    if (db_ptr) sqlite3_close((sqlite3 *)db_ptr);
}

const char *rowlog_errmsg(void *db_ptr) {
    return sqlite3_errmsg((sqlite3 *)db_ptr);
}

int64_t rowlog_insert(void *db_ptr, const rowlog_entry_t *e) {
    sqlite3 *db = (sqlite3 *)db_ptr;
    static const char *sql =
        "INSERT INTO format_log (ts_ns, site, rec_id, name, score, cap,"
        " line_len, truncated, latency_ns, line)"
        " VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10);";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) {
        fprintf(stderr, "rowlog: prepare insert: %s\n", sqlite3_errmsg(db));
        return -1;
    }
    sqlite3_bind_int64(st, 1, e->ts_ns);
    sqlite3_bind_text(st, 2, e->site ? e->site : "?", -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 3, e->rec_id);
    sqlite3_bind_text(st, 4, e->name ? e->name : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(st, 5, e->score);
    sqlite3_bind_int64(st, 6, (int64_t)e->cap);
    sqlite3_bind_int(st, 7, e->line_len);
    sqlite3_bind_int(st, 8, e->truncated ? 1 : 0);
    sqlite3_bind_int64(st, 9, e->latency_ns);
    sqlite3_bind_text(st, 10, e->line ? e->line : "", e->line_len, SQLITE_TRANSIENT);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        fprintf(stderr, "rowlog: insert step: %s\n", sqlite3_errmsg(db));
        return -1;
    }
    return sqlite3_last_insert_rowid(db);
}

int64_t rowlog_count(void *db_ptr) {
    sqlite3 *db = (sqlite3 *)db_ptr;
    sqlite3_stmt *st = NULL;
    int64_t n = -1;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM format_log;", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return n;
}

int rowlog_for_each(void *db_ptr, int limit, int offset, const char *site,
                    rowlog_row_fn fn, void *ctx) {
    sqlite3 *db = (sqlite3 *)db_ptr;
    const char *sql_site =
        "SELECT id, ts_ns, site, rec_id, name, score, cap, line_len,"
        " truncated, latency_ns, line FROM format_log"
        " WHERE site=?1 ORDER BY id DESC LIMIT ?2 OFFSET ?3;";
    const char *sql_all =
        "SELECT id, ts_ns, site, rec_id, name, score, cap, line_len,"
        " truncated, latency_ns, line FROM format_log"
        " ORDER BY id DESC LIMIT ?1 OFFSET ?2;";
    sqlite3_stmt *st = NULL;
    int rc;
    if (site && *site) {
        rc = sqlite3_prepare_v2(db, sql_site, -1, &st, NULL);
        if (rc == SQLITE_OK) {
            sqlite3_bind_text(st, 1, site, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 2, limit);
            sqlite3_bind_int(st, 3, offset);
        }
    } else {
        rc = sqlite3_prepare_v2(db, sql_all, -1, &st, NULL);
        if (rc == SQLITE_OK) {
            sqlite3_bind_int(st, 1, limit);
            sqlite3_bind_int(st, 2, offset);
        }
    }
    if (rc != SQLITE_OK) {
        fprintf(stderr, "rowlog: prepare query: %s\n", sqlite3_errmsg(db));
        return -1;
    }
    int rows = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        rowlog_entry_t e;
        memset(&e, 0, sizeof e);
        e.row_id = sqlite3_column_int64(st, 0);
        e.ts_ns = sqlite3_column_int64(st, 1);
        e.site = (const char *)sqlite3_column_text(st, 2);
        e.rec_id = sqlite3_column_int(st, 3);
        e.name = (const char *)sqlite3_column_text(st, 4);
        e.score = sqlite3_column_double(st, 5);
        e.cap = (size_t)sqlite3_column_int64(st, 6);
        e.line_len = sqlite3_column_int(st, 7);
        e.truncated = sqlite3_column_int(st, 8);
        e.latency_ns = sqlite3_column_int64(st, 9);
        e.line = (const char *)sqlite3_column_text(st, 10);
        if (fn(ctx, &e) != 0) break;
        rows++;
    }
    sqlite3_finalize(st);
    return rows;
}

int rowlog_stats(void *db_ptr, int64_t *total, int64_t *truncated,
                 double *avg_lat_ns, int64_t *max_lat_ns) {
    sqlite3 *db = (sqlite3 *)db_ptr;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db,
            "SELECT COUNT(*), COALESCE(SUM(truncated),0),"
            " COALESCE(AVG(latency_ns),0), COALESCE(MAX(latency_ns),0)"
            " FROM format_log;", -1, &st, NULL) != SQLITE_OK) {
        return -1;
    }
    if (sqlite3_step(st) == SQLITE_ROW) {
        if (total) *total = sqlite3_column_int64(st, 0);
        if (truncated) *truncated = sqlite3_column_int64(st, 1);
        if (avg_lat_ns) *avg_lat_ns = sqlite3_column_double(st, 2);
        if (max_lat_ns) *max_lat_ns = sqlite3_column_int64(st, 3);
    }
    sqlite3_finalize(st);
    return 0;
}
