/*
 * 把一次真实的 300000 元素追加过程产生的扩容事件写入 SQLite 扩容表。
 * 直接链接生产版 reallocptr.o（无故障注入、无跟踪宏），
 * 因此落库的扩容次数就是真实热路径跑出来的计数。
 *
 * 用法: vec_db_ingest <db_path> [run_id] [n_elements]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>
#include "reallocptr.h"

#ifndef N_ELEMENTS
#define N_ELEMENTS 300000
#endif

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <db_path> [run_id] [n]\n", argv[0]);
        return 2;
    }
    const char *db_path = argv[1];
    long run_id = argc > 2 ? atol(argv[2]) : 1;
    long n = argc > 3 ? atol(argv[3]) : N_ELEMENTS;
    if (run_id <= 0 || n <= 0) { fprintf(stderr, "bad run_id/n\n"); return 2; }

    sqlite3 *db = NULL;
    if (sqlite3_open(db_path, &db) != SQLITE_OK) {
        fprintf(stderr, "open db failed: %s\n", sqlite3_errmsg(db));
        return 1;
    }
    char *err = NULL;
    if (sqlite3_exec(db,
        "CREATE TABLE IF NOT EXISTS vec_growth ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, run_id INTEGER NOT NULL,"
        "grow_seq INTEGER NOT NULL, old_cap INTEGER NOT NULL,"
        "new_cap INTEGER NOT NULL, elements_at_move INTEGER NOT NULL,"
        "created_at TEXT NOT NULL DEFAULT (datetime('now')));"
        "CREATE TABLE IF NOT EXISTS vec_run ("
        "run_id INTEGER PRIMARY KEY, array_len INTEGER NOT NULL,"
        "array_cap INTEGER NOT NULL, grow_count INTEGER NOT NULL,"
        "p99_ns REAL, note TEXT,"
        "created_at TEXT NOT NULL DEFAULT (datetime('now')));",
        NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "schema failed: %s\n", err);
        sqlite3_free(err); sqlite3_close(db); return 1;
    }

    vec_t x;
    vec_init(&x);

    sqlite3_stmt *ins_g = NULL;
    if (sqlite3_prepare_v2(db,
        "INSERT INTO vec_growth(run_id,grow_seq,old_cap,new_cap,"
        "elements_at_move) VALUES(?,?,?,?,?)", -1, &ins_g, NULL) != SQLITE_OK) {
        fprintf(stderr, "prepare growth failed: %s\n", sqlite3_errmsg(db));
        return 1;
    }

    sqlite3_exec(db, "BEGIN", NULL, NULL, NULL);
    size_t prev_cap = 0, prev_grows = 0;
    for (long i = 0; i < n; i++) {
        if (!vec_push(&x, (int)i)) {
            fprintf(stderr, "push failed at %ld\n", i);
            sqlite3_close(db); return 1;
        }
        if (vec_grows(&x) != prev_grows) {
            prev_grows = vec_grows(&x);
            sqlite3_bind_int64(ins_g, 1, run_id);
            sqlite3_bind_int64(ins_g, 2, (sqlite3_int64)prev_grows);
            sqlite3_bind_int64(ins_g, 3, (sqlite3_int64)prev_cap);
            sqlite3_bind_int64(ins_g, 4, (sqlite3_int64)vec_cap(&x));
            sqlite3_bind_int64(ins_g, 5, i); /* 搬家发生时的元素下标 */
            if (sqlite3_step(ins_g) != SQLITE_DONE) {
                fprintf(stderr, "insert growth failed: %s\n",
                        sqlite3_errmsg(db));
                return 1;
            }
            sqlite3_reset(ins_g);
            prev_cap = vec_cap(&x);
        }
    }
    sqlite3_finalize(ins_g);

    sqlite3_stmt *ins_r = NULL;
    sqlite3_prepare_v2(db,
        "INSERT INTO vec_run(run_id,array_len,array_cap,grow_count,note)"
        " VALUES(?,?,?,?,?)", -1, &ins_r, NULL);
    sqlite3_bind_int64(ins_r, 1, run_id);
    sqlite3_bind_int64(ins_r, 2, (sqlite3_int64)vec_len(&x));
    sqlite3_bind_int64(ins_r, 3, (sqlite3_int64)vec_cap(&x));
    sqlite3_bind_int64(ins_r, 4, (sqlite3_int64)vec_grows(&x));
    sqlite3_bind_text(ins_r, 5, "acceptance 300k append", -1, SQLITE_TRANSIENT);
    sqlite3_step(ins_r);
    sqlite3_finalize(ins_r);
    sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);

    printf("ingested run=%ld len=%zu cap=%zu grows=%zu -> %s\n",
           run_id, vec_len(&x), vec_cap(&x), vec_grows(&x), db_path);
    vec_free(&x);
    sqlite3_close(db);
    return 0;
}
