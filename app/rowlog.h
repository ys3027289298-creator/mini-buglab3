#ifndef ROWLOG_H
#define ROWLOG_H

#include <stddef.h>
#include <stdint.h>

/*
 * 格式化调用日志：落 SQLite 表 format_log。
 * 每次 row_format 调用（九个管线调用点 + 前端接口）写一行，
 * 记录调用点、容量、实际写入长度、是否截断、单次耗时与输出内容。
 */

typedef struct {
    int64_t row_id;       /* format_log.id（查询时填充；插入前为 0） */
    int64_t ts_ns;        /* CLOCK_REALTIME 纳秒时间戳 */
    const char *site;     /* 九个调用点之一的 tag，或 api_manual */
    int rec_id;           /* 记录 id */
    const char *name;     /* 记录名（原始输入） */
    double score;         /* 记录 score */
    size_t cap;           /* 调用方给的缓冲容量 */
    int line_len;         /* row_format 返回的实际写入字节数 */
    int truncated;        /* 是否发生截断 */
    int64_t latency_ns;   /* 单次格式化耗时 */
    const char *line;     /* 实际写入缓冲的那一行（截断后的内容） */
} rowlog_entry_t;

int64_t rowlog_now_ns(void);

/* 打开/创建数据库并建表。db_out 为不透明 sqlite3*。返回 0 成功。 */
int rowlog_open(const char *path, void **db_out);
int rowlog_init(void *db);
void rowlog_close(void *db);
const char *rowlog_errmsg(void *db);

/* 插入一条日志，返回新行 id（>=1），失败返回 -1。 */
int64_t rowlog_insert(void *db, const rowlog_entry_t *e);

int64_t rowlog_count(void *db);

typedef int (*rowlog_row_fn)(void *ctx, const rowlog_entry_t *e);

/* 按 id 倒序枚举最近 limit 行；site 非 NULL 时按调用点过滤。 */
int rowlog_for_each(void *db, int limit, int offset, const char *site,
                    rowlog_row_fn fn, void *ctx);

/* 汇总：总数、截断数、平均/最大单次耗时（ns）。 */
int rowlog_stats(void *db, int64_t *total, int64_t *truncated,
                 double *avg_lat_ns, int64_t *max_lat_ns);

#endif /* ROWLOG_H */
