#ifndef CFGDB_H
#define CFGDB_H

#include <sqlite3.h>
#include <pthread.h>
#include <stddef.h>

/*
 * 配置数据库（SQLite，权威数据源）。
 *
 * 两张配置表：config_net（网络配置，层级锁 NET 保护的子系统）
 *             config_store（存储配置，层级锁 STORE 保护的子系统）
 * 一张变更请求表 change_requests：前端/接口提交的变更内容先落库为
 * PENDING 行，应用路径再【从数据库读回】内容执行——满足“变更内容从数据库读”。
 * 变更记录本身追加到存储侧的变更日志文件（见 changelog.h）。
 *
 * 并发模型：cfgdb_t 持有一条持久连接（WAL + busy_timeout），由内部
 * db->mu 串行化所有驱动调用。该驱动锁只在单次数据库调用期间持有，
 * 从不跨层级锁获取，因此不参与 NET->STORE->LOG 层级图，也不可能成环。
 */

#define CFG_KIND_NET   1
#define CFG_KIND_STORE 2
#define CFG_KIND_MIXED 3

typedef struct {
    long long id;
    int kind;
    char net_payload[4096];
    char store_payload[4096];
    char status[16];
    long long created_at_ms;
    long long applied_at_ms;
} cfg_request_row_t;

typedef struct cfgdb {
    char dir[512];
    char path[600];
    sqlite3 *conn;
    pthread_mutex_t mu;
} cfgdb_t;

/* 在 dir 下打开/初始化 cfg.db，建表并播种默认配置。dir 不存在会创建。 */
int cfgdb_open(cfgdb_t *db, const char *dir);
void cfgdb_close(cfgdb_t *db);

/* 插入一条变更请求（内容来自接口/前端），返回自增 id；失败 -1。 */
long long cfgdb_insert_request(cfgdb_t *db, int kind,
                                const char *net_json, const char *store_json);

/* 按 id 读回请求内容（“变更内容从数据库读”）；找到返回 0，否则 -1。 */
int cfgdb_get_request(cfgdb_t *db, long long id, cfg_request_row_t *row);

/* 更新请求状态：PENDING / APPLIED / FAILED。 */
int cfgdb_mark_request(cfgdb_t *db, long long id, const char *status);

/* 在一个事务里把 JSON 对象 {"k":"v",...} 的键值 upsert 进对应配置表。
 * kind 取 CFG_KIND_NET / CFG_KIND_STORE；obj 为 minjson 的 J_OBJ。 */
struct jval;
int cfgdb_apply_kv(cfgdb_t *db, int kind, const struct jval *obj);

/* 把某类当前配置序列化成 JSON 对象文本 {"k":"v",...} 写入 out。 */
int cfgdb_config_object_json(cfgdb_t *db, int kind, char *out, size_t n);

/* 最近请求列表的 JSON 数组（供接口调试/验收）。 */
int cfgdb_recent_requests_json(cfgdb_t *db, int limit, char *out, size_t n);

/* 当前毫秒时间戳（UTC 墙上时间，仅用于记录）。 */
long long cfg_now_ms(void);

#endif /* CFGDB_H */
