#include "permdb.h"

#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct permdb {
    sqlite3        *conn;
    pthread_mutex_t mu;
};

static int exec_schema(permdb_t *db) {
    const char *schema =
        "CREATE TABLE IF NOT EXISTS file_permissions ("
        "  id              INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  path            TEXT UNIQUE NOT NULL,"
        "  bits            INTEGER NOT NULL CHECK(bits BETWEEN 0 AND 7),"
        "  created_ms      INTEGER NOT NULL,"
        "  updated_ms      INTEGER NOT NULL,"
        "  writes_accepted INTEGER NOT NULL DEFAULT 0,"
        "  writes_rejected INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_file_permissions_path"
        "  ON file_permissions(path);";
    char *err = NULL;
    if (sqlite3_exec(db->conn, schema, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "permdb schema: %s\n", err ? err : "?");
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

int permdb_open(permdb_t **out, const char *db_path) {
    if (!out || !db_path) return -1;
    permdb_t *db = calloc(1, sizeof(*db));
    if (!db) return -1;
    pthread_mutex_init(&db->mu, NULL);

    int rc = sqlite3_open_v2(db_path, &db->conn,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK) {
        if (db->conn) sqlite3_close(db->conn);
        pthread_mutex_destroy(&db->mu);
        free(db);
        return -1;
    }
    sqlite3_busy_timeout(db->conn, 5000);
    sqlite3_exec(db->conn, "PRAGMA journal_mode=WAL;", NULL, NULL, NULL);
    sqlite3_exec(db->conn, "PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);
    if (exec_schema(db) != 0) {
        sqlite3_close(db->conn);
        pthread_mutex_destroy(&db->mu);
        free(db);
        return -1;
    }
    *out = db;
    return 0;
}

void permdb_close(permdb_t *db) {
    if (!db) return;
    pthread_mutex_lock(&db->mu);
    sqlite3_close(db->conn);
    db->conn = NULL;
    pthread_mutex_unlock(&db->mu);
    pthread_mutex_destroy(&db->mu);
    free(db);
}

int permdb_upsert(permdb_t *db, const char *path, unsigned bits, long long now_ms,
                  long long *id_out) {
    if (!db || !path || bits > 7u) return -1;
    pthread_mutex_lock(&db->mu);
    const char *sql =
        "INSERT INTO file_permissions(path, bits, created_ms, updated_ms)"
        " VALUES(?, ?, ?, ?)"
        " ON CONFLICT(path) DO UPDATE SET bits = excluded.bits,"
        "   updated_ms = excluded.updated_ms;";
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL);
    if (rc == SQLITE_OK) {
        sqlite3_bind_text(st, 1, path, -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 2, (int)bits);
        sqlite3_bind_int64(st, 3, now_ms);
        sqlite3_bind_int64(st, 4, now_ms);
        rc = sqlite3_step(st);
        sqlite3_finalize(st);
    }
    long long id = -1;
    if (rc == SQLITE_DONE || rc == SQLITE_OK) {
        sqlite3_stmt *q = NULL;
        if (sqlite3_prepare_v2(db->conn,
                               "SELECT id FROM file_permissions WHERE path = ?;",
                               -1, &q, NULL) == SQLITE_OK) {
            sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
            if (sqlite3_step(q) == SQLITE_ROW) id = sqlite3_column_int64(q, 0);
            sqlite3_finalize(q);
        }
    }
    pthread_mutex_unlock(&db->mu);
    if (id < 0) return -1;
    if (id_out) *id_out = id;
    return 0;
}

int permdb_set_bits(permdb_t *db, long long id, unsigned bits, long long now_ms) {
    if (!db || bits > 7u) return -1;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(
        db->conn,
        "UPDATE file_permissions SET bits = ?, updated_ms = ? WHERE id = ?;", -1,
        &st, NULL);
    int ok = -1;
    if (rc == SQLITE_OK) {
        sqlite3_bind_int(st, 1, (int)bits);
        sqlite3_bind_int64(st, 2, now_ms);
        sqlite3_bind_int64(st, 3, id);
        if (sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db->conn) > 0)
            ok = 0;
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

int permdb_find(permdb_t *db, const char *path, long long *id_out) {
    if (!db || !path) return -1;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    int ok = -1;
    if (sqlite3_prepare_v2(db->conn,
                           "SELECT id FROM file_permissions WHERE path = ?;", -1,
                           &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, path, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            if (id_out) *id_out = sqlite3_column_int64(st, 0);
            ok = 0;
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

static void fill_row(sqlite3_stmt *st, permdb_row_t *r) {
    memset(r, 0, sizeof(*r));
    r->id = sqlite3_column_int64(st, 0);
    const char *p = (const char *)sqlite3_column_text(st, 1);
    snprintf(r->path, sizeof(r->path), "%s", p ? p : "");
    r->bits = (unsigned)sqlite3_column_int(st, 2);
    r->created_ms = sqlite3_column_int64(st, 3);
    r->updated_ms = sqlite3_column_int64(st, 4);
    r->writes_accepted = sqlite3_column_int64(st, 5);
    r->writes_rejected = sqlite3_column_int64(st, 6);
}

int permdb_count(permdb_t *db) {
    if (!db) return -1;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    int n = -1;
    if (sqlite3_prepare_v2(db->conn,
                           "SELECT COUNT(*) FROM file_permissions;", -1, &st,
                           NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return n;
}

int permdb_get(permdb_t *db, long long id, permdb_row_t *row_out) {
    if (!db || !row_out) return -1;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    int ok = -1;
    if (sqlite3_prepare_v2(
            db->conn,
            "SELECT id, path, bits, created_ms, updated_ms, writes_accepted,"
            " writes_rejected FROM file_permissions WHERE id = ?;",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            fill_row(st, row_out);
            ok = 0;
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

int permdb_list(permdb_t *db, permdb_row_t *rows, int cap) {
    if (!db || !rows || cap <= 0) return 0;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    int n = 0;
    if (sqlite3_prepare_v2(
            db->conn,
            "SELECT id, path, bits, created_ms, updated_ms, writes_accepted,"
            " writes_rejected FROM file_permissions ORDER BY id;",
            -1, &st, NULL) == SQLITE_OK) {
        while (n < cap && sqlite3_step(st) == SQLITE_ROW) fill_row(st, &rows[n++]);
        /* 第 cap 行之后是否还有更多行：用于接口标注 truncated。 */
        if (n == cap && sqlite3_step(st) == SQLITE_ROW) n = cap + 1;
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return n;
}

int permdb_record_write(permdb_t *db, long long id, int accepted) {
    if (!db) return -1;
    pthread_mutex_lock(&db->mu);
    const char *sql =
        accepted ? "UPDATE file_permissions SET writes_accepted ="
                   " writes_accepted + 1, updated_ms = updated_ms WHERE id = ?;"
                 : "UPDATE file_permissions SET writes_rejected ="
                   " writes_rejected + 1, updated_ms = updated_ms WHERE id = ?;";
    sqlite3_stmt *st = NULL;
    int ok = -1;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_DONE) ok = 0;
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}

int permdb_delete(permdb_t *db, long long id) {
    if (!db) return -1;
    pthread_mutex_lock(&db->mu);
    sqlite3_stmt *st = NULL;
    int ok = -1;
    if (sqlite3_prepare_v2(db->conn,
                           "DELETE FROM file_permissions WHERE id = ?;", -1,
                           &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db->conn) > 0)
            ok = 0;
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}
