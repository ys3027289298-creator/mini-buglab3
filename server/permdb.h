/*
 * permdb —— 权限记录表（SQLite）
 *
 * 服务端把每个文件的权限记录持久化到数据库的权限表 file_permissions：
 *
 *   id               INTEGER PRIMARY KEY AUTOINCREMENT
 *   path             TEXT UNIQUE NOT NULL     -- 服务端文件路径
 *   bits             INTEGER NOT NULL         -- 0..7
 *   created_ms       INTEGER NOT NULL
 *   updated_ms       INTEGER NOT NULL
 *   writes_accepted  INTEGER NOT NULL DEFAULT 0
 *   writes_rejected  INTEGER NOT NULL DEFAULT 0
 *
 * 权限记录是数据库里的表，不是旁路配置文件；重启服务后按原路径/原权限
 * 恢复，接口直接查表。
 */
#ifndef PERMDB_H
#define PERMDB_H

#include <stdint.h>

#define PERMDB_PATH_MAX 512
#define PERMDB_ROW_MAX  4096

typedef struct {
    long long id;
    char      path[PERMDB_PATH_MAX];
    unsigned  bits;
    long long created_ms;
    long long updated_ms;
    long long writes_accepted;
    long long writes_rejected;
} permdb_row_t;

typedef struct permdb permdb_t;

/* 打开/创建数据库文件并建表。失败返回 -1。 */
int permdb_open(permdb_t **out, const char *db_path);

void permdb_close(permdb_t *db);

/* 按路径插入或更新权限位；新行 id 通过 id_out 返回（可为 NULL）。 */
int permdb_upsert(permdb_t *db, const char *path, unsigned bits, long long now_ms,
                  long long *id_out);

/* 按 id 改权限位；不存在返回 -1。 */
int permdb_set_bits(permdb_t *db, long long id, unsigned bits, long long now_ms);

/* 按路径查 id；不存在返回 -1。 */
int permdb_find(permdb_t *db, const char *path, long long *id_out);

/* 按 id 取整行；不存在返回 -1。 */
int permdb_get(permdb_t *db, long long id, permdb_row_t *row_out);

/* 列出行：返回实际填充行数；若超过 cap，返回 cap+1 表示被截断（rows 内
 * 只放了前 cap 行）。 */
int permdb_list(permdb_t *db, permdb_row_t *rows, int cap);

/* 表里的总行数；失败返回 -1。 */
int permdb_count(permdb_t *db);

/* 记账一次写尝试结果（accepted=1 成功 / 0 被拒）。 */
int permdb_record_write(permdb_t *db, long long id, int accepted);

/* 删除权限表中的一行（磁盘文件不动）。不存在返回 -1。 */
int permdb_delete(permdb_t *db, long long id);

#endif /* PERMDB_H */
