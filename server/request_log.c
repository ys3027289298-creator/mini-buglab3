/*
 * 时间相减的服务端使用路径：一个请求记录开始/结束时间点，用 timediff
 * 算出耗时，按预算判超时，结果写进 SQLite 的 requests 表。前端按接口
 * 逐笔显示耗时，定时任务按批汇总到 request_stats。
 *
 * 用法：
 *   request_log <db> <hires|same|cross|all> <count>
 *     hires  直接取 CLOCK_MONOTONIC 的秒+纳秒（真实路径）
 *     same   强制开始/结束落在同一秒内（覆盖「截零」回归）
 *     cross  强制跨一秒（对照）
 *     all    hires + same + cross
 * 每行输出：request_id,elapsed_ns,verdict；退出码为 FAIL 数（0 表示全过）。
 *
 * 退出码约定：0 全部通过，1 有断言失败，2 参数/数据库错误。
 * 因此 make 可以直接用它判验收。
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sqlite3.h>
#include "timediff.h"
#include "timeout.h"

#define NS_PER_MS INT64_C(1000000)

static void now_ts(tstamp_t *t) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    t->sec = (int64_t)ts.tv_sec;
    t->nsec = (int32_t)ts.tv_nsec;
}

static void busy_work(int n) {
    volatile unsigned long x = 0;
    for (int i = 0; i < n; i++) x += (unsigned long)i;
}

/* 落库统一走预编译语句：三列整数直接绑定，不动手拼 SQL */
static int insert_row(sqlite3_stmt *st, int id, tstamp_t a, tstamp_t b,
                      int64_t ns, int budget_ms, timeout_verdict_t v) {
    const char *verdict = v == TIMEOUT_WITHIN ? "within"
                        : v == TIMEOUT_EXCEEDED ? "exceeded" : "invalid";
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, a.sec);
    sqlite3_bind_int(st, 3, a.nsec);
    sqlite3_bind_int64(st, 4, b.sec);
    sqlite3_bind_int(st, 5, b.nsec);
    sqlite3_bind_int64(st, 6, ns);
    sqlite3_bind_int(st, 7, budget_ms);
    sqlite3_bind_text(st, 8, verdict, -1, SQLITE_STATIC);
    return sqlite3_step(st) == SQLITE_DONE ? 0 : 1;
}

/* 真实请求循环：同一秒内的短请求必须拿到非零耗时，方向必须为正 */
static int run_hires(int count, FILE *out, sqlite3_stmt *st) {
    int fail = 0;
    for (int id = 1; id <= count; id++) {
        tstamp_t a, b;
        now_ts(&a);
        busy_work(20 + (id % 40));
        now_ts(&b);
        int64_t ns = 0;
        timeout_verdict_t v = timeout_check(a, b, (deadline_t){50}, &ns);
        /* 方向：后一个时间点确实在后 -> 耗时必须为正；
         * 短请求必须非零（旧算法在这里给 0，超时判定随之失真） */
        int ok = ns > 0 && v == TIMEOUT_WITHIN;
        if (!ok) fail++;
        fprintf(out, "%d,%lld,%s\n", 1000 + id, (long long)ns,
                v == TIMEOUT_WITHIN ? "within"
                                    : v == TIMEOUT_EXCEEDED ? "exceeded" : "invalid");
        if (insert_row(st, 1000 + id, a, b, ns, 50, v)) fail++;
    }
    return fail;
}

/* 同一秒内：开始秒固定，结束点在同一秒里往后 1..999 ms，必须逐条精确非零 */
static int run_same_second(int count, FILE *out, sqlite3_stmt *st) {
    int fail = 0;
    int64_t sec = 1700000000;
    for (int id = 1; id <= count; id++) {
        int32_t start_ns = (int32_t)(((int64_t)id * 7919) % 900000000);
        int32_t delta = (int32_t)(1 + ((int64_t)id * 104729) % 9000000);
        tstamp_t a = {sec, start_ns};
        tstamp_t b = {sec, start_ns + delta};
        int64_t ns = 0;
        timeout_verdict_t v = timeout_check(a, b, (deadline_t){50}, &ns);
        /* 关键断言：耗时精确等于纳秒差且非零，结论按同一间隔判 */
        int ok = ns == delta && ns > 0 &&
                 v == (ns <= 50 * NS_PER_MS ? TIMEOUT_WITHIN : TIMEOUT_EXCEEDED);
        if (!ok) fail++;
        fprintf(out, "%d,%lld,%s\n", 2000 + id, (long long)ns,
                v == TIMEOUT_WITHIN ? "within" : "exceeded");
        if (insert_row(st, 2000 + id, a, b, ns, 50, v)) fail++;
    }
    return fail;
}

/* 跨一秒：结束点在下一秒，净间隔 3 ms .. 999 ms 混合，必须与参考相等 */
static int run_cross_second(int count, FILE *out, sqlite3_stmt *st) {
    int fail = 0;
    for (int id = 1; id <= count; id++) {
        int64_t base = 1700000100 + id;
        int32_t an = (int32_t)(999000000 - (id % 500) * 1000000);
        int32_t bn = (int32_t)((id % 500) * 1000000);
        tstamp_t a = {base, an};
        tstamp_t b = {base + 1, bn};
        int64_t ns = 0;
        timeout_verdict_t v = timeout_check(a, b, (deadline_t){1}, &ns);
        int64_t want = INT64_C(1000000000) + (int64_t)bn - an;
        int ok = ns == want && ns > 0 &&
                 v == (ns <= NS_PER_MS ? TIMEOUT_WITHIN : TIMEOUT_EXCEEDED);
        if (!ok) fail++;
        fprintf(out, "%d,%lld,%s\n", 3000 + id, (long long)ns,
                v == TIMEOUT_WITHIN ? "within" : "exceeded");
        if (insert_row(st, 3000 + id, a, b, ns, 1, v)) fail++;
    }
    return fail;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s <db> <hires|same|cross|all> <count>\n", argv[0]);
        return 2;
    }
    const char *dbpath = argv[1];
    const char *mode = argv[2];
    int count = atoi(argv[3]);
    if (count < 0) count = 0;

    sqlite3 *db = 0;
    if (sqlite3_open(dbpath, &db) != SQLITE_OK) {
        fprintf(stderr, "sqlite open failed: %s\n", dbpath);
        return 2;
    }
    sqlite3_stmt *st = 0;
    int rc = sqlite3_prepare_v2(db,
        "INSERT OR REPLACE INTO requests(request_id,start_sec,start_nsec,"
        "end_sec,end_nsec,elapsed_ns,budget_ms,verdict) VALUES(?,?,?,?,?,?,?,?)",
        -1, &st, 0);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "sqlite prepare failed: %s\n", sqlite3_errmsg(db));
        sqlite3_close(db);
        return 2;
    }

    int fail = 0;
    if (!strcmp(mode, "hires") || !strcmp(mode, "all"))
        fail += run_hires(count, stdout, st);
    if (!strcmp(mode, "same") || !strcmp(mode, "all"))
        fail += run_same_second(count, stdout, st);
    if (!strcmp(mode, "cross") || !strcmp(mode, "all"))
        fail += run_cross_second(count, stdout, st);
    if (strcmp(mode, "hires") && strcmp(mode, "same") && strcmp(mode, "cross") &&
        strcmp(mode, "all")) {
        fprintf(stderr, "unknown mode: %s\n", mode);
        fail = -1;
    }
    if (fail >= 0 && sqlite3_finalize(st) != SQLITE_OK) fail++;
    if (fail >= 0) sqlite3_close(db);
    if (fail < 0) return 2;
    return fail == 0 ? 0 : 1;
}
