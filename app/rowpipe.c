/*
 * rowpipe —— 记录格式化流水线：九个 row_format 调用点 + SQLite 日志落表。
 *
 * 背景：sprintf2.row_format 重做后改为“容量受限单遍格式化，返回实际写入
 * 字节数”。本文件把系统里的九个调用点全部接到新契约上；其中四个调用点
 * （ingest / export_csv / api_render / metric_tag）原来按旧语义判断
 * 成功与否（把返回值当成“期望长度”，或用 n<0 表示缓冲不足），已一并
 * 迁移为：n<0 仅表示非法参数；超长由 truncated 标志表达，按截断成功处理
 * 并落库，不再误判失败、更不会写穿缓冲。
 *
 * 用法:
 *   rowpipe --db <rowlog.db> --samples <real_rows.tsv> [--cycles N]
 *   rowpipe --selfcheck
 */
#define _POSIX_C_SOURCE 200809L
#include "sprintf2.h"
#include "rowlog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <errno.h>

static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

typedef struct {
    int n;            /* row_format 返回：实际写入字节数 */
    int truncated;   /* 是否截断 */
    int64_t latency_ns;
} site_result_t;

/* 站点决策：0=完整；1=截断但已安全写入前缀；-1=调用错误（非法参数）。 */
typedef int (*site_fn)(const row_t *r, char *buf, size_t cap, site_result_t *res);

/* ------------------------------------------------------------------ */
/* 九个调用点。每个函数内部恰好一次 row_format_ex 调用，容量实参就是   */
/* 该站点缓冲的大小；计时只包住这一次格式化。                          */
/* ------------------------------------------------------------------ */

/* 调用点 1/9 · ingest 接入层，缓冲 128。
 * 【旧语义判断点①】旧代码：`int n = row_format(...); if (n < 0) 拒绝;`
 * 旧契约声称缓冲不足返回 -1，而旧实现溢出后返回完整期望长度，判断完全
 * 失真。迁移后用 truncated 区分“截断”与“错误”。 */
static int cs01_ingest(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 1 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

/* 调用点 2/9 · validate 校验快照，缓冲 64。原本就用 strlen(out) 判断。 */
static int cs02_validate(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 2 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

/* 调用点 3/9 · audit 审计轨迹，缓冲 256。 */
static int cs03_audit(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 3 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

/* 调用点 4/9 · export_csv 导出，缓冲 512。
 * 【旧语义判断点②】旧代码拿返回的“期望长度”和 cap 比较来决定成败，
 * 超长时旧函数返回完整长度（>=cap）触发误判或越界拷贝。迁移后返回值
 * 即实际写入长度，直接可用。 */
static int cs04_export_csv(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 4 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

/* 调用点 5/9 · api_render 接口响应渲染，缓冲 128。
 * 【旧语义判断点③】旧代码 `if (n < 0) return 500;` 并按 n 发送字节；
 * 新契约下 n 是实际长度，可直接作为响应体长度。 */
static int cs05_api_render(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 5 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

/* 调用点 6/9 · metric_tag 指标标签，缓冲 48（小缓冲，最常被超长名触发）。
 * 【旧语义判断点④】旧代码 `if (n < 0) 丢弃指标`；长记录名在旧实现里
 * 直接栈写穿（本任务的原始事故点）。迁移后截断也能产出合法前缀标签。 */
static int cs06_metric_tag(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 6 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

/* 调用点 7/9 · search_index 检索索引文档，缓冲 192。 */
static int cs07_search_index(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 7 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

/* 调用点 8/9 · notify 通知载荷，缓冲 96。 */
static int cs08_notify(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 8 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

/* 调用点 9/9 · archive_wal 归档 WAL 行，缓冲 1024。 */
static int cs09_archive_wal(const row_t *r, char *buf, size_t cap, site_result_t *res) {
    int trunc = 0;
    int64_t t0 = now_ns();
    int n = row_format_ex(r, buf, cap, &trunc); /* 调用点 9 */
    int64_t t1 = now_ns();
    res->n = n; res->truncated = trunc; res->latency_ns = t1 - t0;
    return n < 0 ? -1 : (trunc ? 1 : 0);
}

typedef struct {
    const char *tag;
    const char *cn;
    size_t cap;
    int legacy_migrated; /* 1 = 四个按旧语义判成败的调用点之一 */
    site_fn fn;
} site_def_t;

static const site_def_t SITES[9] = {
    {"ingest",       "接入记录",  128, 1, cs01_ingest},
    {"validate",     "校验快照",   64, 0, cs02_validate},
    {"audit",        "审计轨迹",  256, 0, cs03_audit},
    {"export_csv",   "CSV导出",   512, 1, cs04_export_csv},
    {"api_render",   "接口渲染",  128, 1, cs05_api_render},
    {"metric_tag",   "指标标签",   48, 1, cs06_metric_tag},
    {"search_index", "检索索引",  192, 0, cs07_search_index},
    {"notify",       "通知载荷",   96, 0, cs08_notify},
    {"archive_wal",  "归档WAL",  1024, 0, cs09_archive_wal},
};

/* ---------------- 样本 TSV 加载（与验收语料同格式） ---------------- */
typedef struct { int id; char name[512]; double score; } pipe_sample_t;

static int load_samples(const char *path, pipe_sample_t **out) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "rowpipe: cannot open %s: %s\n", path, strerror(errno)); return -1; }
    size_t cap = 256, n = 0;
    pipe_sample_t *arr = malloc(cap * sizeof(*arr));
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;
        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        *t2 = '\0';
        pipe_sample_t s;
        s.id = (int)strtol(line, NULL, 10);
        strncpy(s.name, t1 + 1, sizeof s.name - 1);
        s.name[sizeof s.name - 1] = '\0';
        s.score = strtod(t2 + 1, NULL);
        if (n == cap) { cap *= 2; pipe_sample_t *na = realloc(arr, cap * sizeof(*arr)); if (!na) { free(arr); fclose(f); return -1; } arr = na; }
        arr[n++] = s;
    }
    fclose(f);
    *out = arr;
    return (int)n;
}

/* ---------------- 自检：四个迁移点的新成败语义 ---------------- */
static int run_selfcheck(void) {
    int failures = 0;
    char longname[400];
    memset(longname, 'Z', sizeof longname - 1);
    longname[sizeof longname - 1] = '\0';
    row_t long_row = {42, longname, 3.14159};
    row_t short_row = {7, "alice", 12.5};
    char long_ref[640];
    int long_full = sprintf(long_ref, "%d,%s,%.3f", long_row.id, long_row.name, long_row.score);

    printf("CALLSITE MIGRATION SELF-CHECK\n");
    for (int i = 0; i < 9; ++i) {
        const site_def_t *d = &SITES[i];
        char buf[1024];
        site_result_t res;
        int st_long = d->fn(&long_row, buf, d->cap, &res);
        int exp_long_n = (long_full < (int)d->cap) ? long_full : (int)d->cap - 1;
        int exp_long_st = (long_full >= (int)d->cap) ? 1 : 0;
        int ok_long = (st_long == exp_long_st) && (res.n == exp_long_n)
                      && (res.truncated == exp_long_st) && (buf[res.n] == '\0')
                      && (memcmp(buf, long_ref, (size_t)res.n) == 0);
        site_result_t r2;
        char buf2[1024];
        int st_short = d->fn(&short_row, buf2, d->cap, &r2);
        int short_full = 14; /* "7,alice,12.500" */
        int ok_short;
        if (d->cap >= (size_t)(short_full + 1)) {
            ok_short = (st_short == 0) && (r2.n == short_full) && (r2.truncated == 0)
                       && (strcmp(buf2, "7,alice,12.500") == 0);
        } else {
            int exp = (int)d->cap - 1;
            ok_short = (st_short == 1) && (r2.n == exp) && (r2.truncated == 1)
                       && (strncmp(buf2, "7,alice,12.500", (size_t)exp) == 0);
        }
        printf("  %02d %-12s cap=%-4zu legacy=%s long=%s short=%s\n",
               i + 1, d->tag, d->cap, d->legacy_migrated ? "migrated" : "new-contract",
               ok_long ? "OK" : "FAIL", ok_short ? "OK" : "FAIL");
        if (!ok_long || !ok_short) failures++;
    }
    /* 非法参数仍返回 -1（唯一的错误路径）。 */
    site_result_t res; char buf[16];
    int st_bad = SITES[5].fn(NULL, buf, sizeof buf, &res);
    printf("  bad-arg(NULL row) -> status=%d (expect -1) %s\n", st_bad, st_bad == -1 ? "OK" : "FAIL");
    if (st_bad != -1) failures++;

    printf("SELFCHECK %s (%d failure(s))\n", failures ? "FAILED" : "PASS", failures);
    return failures ? 1 : 0;
}

/* ---------------- 正式流水线：样本 × 9 站点 → SQLite ---------------- */
static int run_pipeline(const char *dbpath, const char *samples_path, int cycles) {
    pipe_sample_t *samples = NULL;
    int ns = load_samples(samples_path, &samples);
    if (ns <= 0) return 2;

    void *db = NULL;
    if (rowlog_open(dbpath, &db) != 0) return 2;
    if (rowlog_init(db) != 0) { rowlog_close(db); return 2; }

    long long total_calls = 0, total_inserts = 0, total_errors = 0;
    long long site_ok[9] = {0}, site_trunc[9] = {0}, site_err[9] = {0};

    for (int c = 0; c < cycles; ++c) {
        for (int si = 0; si < ns; ++si) {
            pipe_sample_t *s = &samples[si];
            row_t r = {s->id, s->name, s->score};
            for (int i = 0; i < 9; ++i) {
                const site_def_t *d = &SITES[i];
                char buf[1024]; /* 最大站点容量 1024；实际只写 d->cap 以内 */
                site_result_t res;
                memset(&res, 0, sizeof res);
                int st = d->fn(&r, buf, d->cap, &res);
                total_calls++;
                if (st < 0 || res.n < 0) {
                    total_errors++; site_err[i]++;
                    continue;
                }
                if (st == 1) site_trunc[i]++; else site_ok[i]++;

                rowlog_entry_t e;
                memset(&e, 0, sizeof e);
                e.ts_ns = rowlog_now_ns();
                e.site = d->tag;
                e.rec_id = r.id;
                e.name = r.name;
                e.score = r.score;
                e.cap = d->cap;
                e.line_len = res.n;
                e.truncated = res.truncated;
                e.latency_ns = res.latency_ns;
                e.line = buf;
                int64_t rid = rowlog_insert(db, &e);
                if (rid < 0) total_errors++; else total_inserts++;
            }
        }
    }

    int64_t db_count = rowlog_count(db);
    printf("PIPELINE db=%s samples=%d cycles=%d sites=9 calls=%lld inserts=%lld db_rows=%lld errors=%lld\n",
           dbpath, ns, cycles, total_calls, total_inserts, (long long)db_count, total_errors);
    for (int i = 0; i < 9; ++i) {
        const site_def_t *d = &SITES[i];
        printf("CALLSITE %02d tag=%-12s cap=%-4zu legacy=%-8s ok=%lld truncated=%lld errors=%lld\n",
               i + 1, d->tag, d->cap, d->legacy_migrated ? "migrated" : "n/a",
               site_ok[i], site_trunc[i], site_err[i]);
    }
    rowlog_close(db);
    free(samples);

    int ok = (total_errors == 0) && (db_count == total_inserts);
    printf("PIPELINE_RESULT %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

static void usage(void) {
    fprintf(stderr, "usage: rowpipe --db PATH --samples TSV [--cycles N]\n"
                    "       rowpipe --selfcheck\n");
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *dbpath = NULL, *samples = NULL;
    int cycles = 1, selfcheck = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--db") && i + 1 < argc) dbpath = argv[++i];
        else if (!strcmp(argv[i], "--samples") && i + 1 < argc) samples = argv[++i];
        else if (!strcmp(argv[i], "--cycles") && i + 1 < argc) cycles = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--selfcheck")) selfcheck = 1;
        else { usage(); return 2; }
    }
    if (selfcheck) return run_selfcheck();
    if (!dbpath || !samples || cycles < 1) { usage(); return 2; }
    return run_pipeline(dbpath, samples, cycles);
}
