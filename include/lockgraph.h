#ifndef LOCKGRAPH_H
#define LOCKGRAPH_H

#include <pthread.h>
#include <stddef.h>

/*
 * 锁持有层级图（hierarchy graph）的运行时记录器 + 成环检查。
 *
 * 用法：
 *   lg_init(&g, n_nodes);
 *   lg_node(&g, id, "NET", 1, "网络配置");
 *   ...
 *   lg_lock(&g, node_id, &mutex);   // 内部记录“持有栈 -> node”的边，并计时
 *   ... 临界区 ...
 *   lg_unlock(&g, node_id, &mutex);
 *   lg_find_cycle(&g, path, sizeof path);  // DFS 成环检查
 *
 * 边的语义：线程在已持有集合 H 时又获取 node，则记录每条 h -> node。
 * 固定层级顺序的系统（NET=0 level1 -> STORE=1 level2 -> LOG=2 level3）
 * 只会产出沿层级向下的边，DFS 必然无环。
 */

#define LG_MAX_NODES 8

typedef struct lg_tls {
    struct lg_tls *next; /* 挂到 graph 的 tls 链表上，便于汇总 */
    long long *wait_ns;  /* 每次加锁的等待纳秒样本（线程私有） */
    int *wait_node;      /* 与 wait_ns 平行的节点 id */
    size_t nwait, cap_wait;
    int held[LG_MAX_NODES]; /* 当前持有的节点栈（LIFO） */
    int depth;
} lg_tls_t;

typedef struct {
    pthread_mutex_t guard; /* 仅保护图边表与 tls 链表；本身不在层级图中 */
    int n_nodes;
    const char *name[LG_MAX_NODES];
    int level[LG_MAX_NODES];
    const char *protects[LG_MAX_NODES];
    long long edge_count[LG_MAX_NODES][LG_MAX_NODES];
    long long acquire_count[LG_MAX_NODES];
    pthread_key_t key;
    lg_tls_t *tls_list;
} lockgraph_t;

void lg_init(lockgraph_t *g, int n_nodes);
void lg_node(lockgraph_t *g, int id, const char *name, int level, const char *protects);
void lg_destroy(lockgraph_t *g);

/* 取得（必要时创建）当前线程的样本栈。指针在线程退出后仍有效（不注册析构），
 * 供压测主线程 join 后汇总。 */
lg_tls_t *lg_tls_get(lockgraph_t *g);

/* 记录层级边、计时并加锁；返回本次在 pthread_mutex_lock 上阻塞的纳秒数，
 * 同时把样本追加进当前线程的 wait 数组。 */
long long lg_lock(lockgraph_t *g, int node, pthread_mutex_t *mu);
void lg_unlock(lockgraph_t *g, int node, pthread_mutex_t *mu);

/* DFS 成环检查。返回 1 表示存在环，path（可为 NULL）写入环路径如 "STORE->NET"。 */
int lg_find_cycle(lockgraph_t *g, char *path, size_t pathsz);

/* 输出数据集/图文件；成功返回 0。 */
int lg_write_json(lockgraph_t *g, const char *path, int cycle_found, const char *cycle_path);
int lg_write_dot(lockgraph_t *g, const char *path);
int lg_write_text(lockgraph_t *g, const char *path);

/* 等待时长汇总（所有线程样本合并）。 */
typedef struct {
    size_t count;
    long long min_ns, max_ns, sum_ns;
    long long p50_ns, p95_ns, p99_ns;
} lg_wait_stats_t;

void lg_wait_stats_all(lockgraph_t *g, lg_wait_stats_t *out);
void lg_wait_stats_node(lockgraph_t *g, int node, lg_wait_stats_t *out);

/* 取全部等待样本的扁平副本（malloc，调用方 free）。 */
size_t lg_collect_wait_ns(lockgraph_t *g, long long **out);

#endif /* LOCKGRAPH_H */
