#ifndef CFGCHANGE_H
#define CFGCHANGE_H

#include <pthread.h>
#include "cfgdb.h"
#include "changelog.h"
#include "lockgraph.h"
#include "minjson.h"

/* 变更类型（与数据库 kind 取值一致）。 */
#define CFG_CHANGE_NET   CFG_KIND_NET   /* 1：只改网络配置 */
#define CFG_CHANGE_STORE CFG_KIND_STORE  /* 2：只改存储配置 */
#define CFG_CHANGE_MIXED CFG_KIND_MIXED  /* 3：同时改两种配置（混合变更） */

/* 层级图节点 id（与 lockgraph 的节点下标对应）。
 * 固定加锁层级：NET(level1) -> STORE(level2) -> LOG(level3，叶子)。 */
enum {
    LG_NODE_NET = 0,
    LG_NODE_STORE = 1,
    LG_NODE_LOG = 2,
    LG_NODE_SYS_COUNT = 3
};

typedef struct {
    int kind;                 /* CFG_CHANGE_* */
    long long request_id;     /* 数据库 change_requests.id；直接驱动可为 0 */
    const char *net_json;     /* 网络配置 JSON 对象文本，如 {"listen_port":"9090"} */
    const char *store_json;   /* 存储配置 JSON 对象文本 */
} cfg_change_req_t;

typedef struct {
    long long request_id;
    long long log_seq;
    int net_applied;
    int store_applied;
    long long wait_ns;        /* 本次在外层层级锁上的阻塞等待合计 */
    char message[256];
} cfg_change_result_t;

typedef struct cfg_system {
    char dir[512];
    cfgdb_t db;
    changelog_t log;
    pthread_mutex_t net_mu;   /* 层级 1：网络配置变更锁（非递归/错误检查） */
    pthread_mutex_t store_mu; /* 层级 2：存储配置变更锁；固定在 NET 之后获取 */
    lockgraph_t *graph;       /* 可选：测量/成环检查时注入运行时图记录器 */
} cfg_system_t;

/* 打开/初始化整套系统：数据目录、SQLite 库、变更日志、两把层级锁。 */
int cfg_system_open(cfg_system_t *s, const char *dir);
void cfg_system_close(cfg_system_t *s);

/* 注入层级图记录器（压测与成环检查用；传 NULL 关闭记录）。 */
void cfg_system_set_graph(cfg_system_t *s, lockgraph_t *g);

/*
 * 调用入口一（前端/HTTP 接口）：cfgserver 的 POST /api/changes 走这里。
 * 把变更内容写入数据库 change_requests，随后【从数据库读回】内容，
 * 再进入唯一的外层加锁入口 cfg_change_apply()，最后回写请求状态。
 */
int cfg_change_submit(cfg_system_t *s, const cfg_change_req_t *req,
                      cfg_change_result_t *out);

/*
 * 调用入口二（数据库队列/worker 路径）：按 request_id 从数据库读取
 * PENDING 变更内容并应用。混合变更的“从库读”验收路径使用它。
 */
int cfg_change_process_pending(cfg_system_t *s, long long request_id,
                               cfg_change_result_t *out);

/*
 * 调用入口三（压测/验收直接驱动）：唯一的外层加锁入口。
 * 按 kind 决定锁集合，并严格按 NET -> STORE 的固定层级加锁，
 * 然后调用无锁内层 cfg_change_apply_locked()，最后逆序释放。
 * 任何调用方都不应绕过本函数直接重复加 net_mu/store_mu。
 */
int cfg_change_apply(cfg_system_t *s, const cfg_change_req_t *req,
                     cfg_change_result_t *out);

/*
 * 内层执行体（拆内层后的无锁核心）——函数名中的 _locked 就是前提契约。
 *
 * 前提 PRECONDITION（调用者必须已经保证，本函数绝不自行加 net/store 锁）：
 *   kind == CFG_CHANGE_NET:
 *       已持有 s->net_mu（层级 NET=1）；
 *   kind == CFG_CHANGE_STORE:
 *       已持有 s->store_mu（层级 STORE=2）；
 *   kind == CFG_CHANGE_MIXED:
 *       已按 NET -> STORE 的顺序同时持有 s->net_mu 与 s->store_mu。
 * 本函数只允许获取更低层级的日志锁 s->log.mu（LOG=3，叶子）。
 * 由 cfg_change_apply 在正确加锁后调用；测试也可在手动满足前提时直接调用。
 *
 * net_obj/store_obj 是已解析的 JSON 对象（可为 NULL 表示该类不变更）。
 */
int cfg_change_apply_locked(cfg_system_t *s, const cfg_change_req_t *req,
                            const jval_t *net_obj, const jval_t *store_obj,
                            cfg_change_result_t *out);

#endif /* CFGCHANGE_H */
