#ifndef CHANGELOG_H
#define CHANGELOG_H

#include <pthread.h>
#include <stddef.h>

/*
 * 存储侧的变更日志（append-only 文本日志文件 dir/change.log）。
 * 每条配置变更成功后追加一行 JSON 记录并 fsync，保证“变更记录落存储的
 * 变更日志”。日志锁 cl->mu 是锁层级图里最低的叶子节点 LOG(level 3)：
 * 只允许在持有 NET/STORE 之后获取，绝不允许反向。
 *
 * 锁拆分约定（与 cfgchange 的 _locked 契约一致）：
 *   changelog_append()        内部自行加锁，供独立调用方使用；
 *   changelog_lock/unlock +
 *   changelog_append_locked() 供已经按层级持有 cl->mu 的调用方使用
 *                             （压测图记录需要把 LOG 边纳入同一张图）。
 */

typedef struct {
    long long seq;
    long long ts_ms;
    long long change_id;
    int kind; /* 1 net / 2 store / 3 mixed */
    char net_json[4096];
    char store_json[4096];
    int result; /* 1=applied */
} cl_record_t;

typedef struct {
    pthread_mutex_t mu;
    int fd;
    long long seq;
    int per_record_fsync; /* 默认 0：write 即落文件页缓存（记录即时可读）；
                           * 置 1（环境 CHANGELOG_FSYNC=1）则每条 fsync，
                           * 换最强耐久但单次变更延迟显著上升。 */
    char path[600];
} changelog_t;

/* 打开/创建日志文件（O_APPEND），并按已有行数恢复 seq。 */
int changelog_open(changelog_t *cl, const char *dir);
void changelog_close(changelog_t *cl);

void changelog_lock(changelog_t *cl);
void changelog_unlock(changelog_t *cl);

/* 追加一条记录（内部加锁）；成功返回日志序号，失败 -1。 */
long long changelog_append(changelog_t *cl, const cl_record_t *r);

/* 追加一条记录；前提：调用者已持有 cl->mu（changelog_lock）。
 * 会分配序号、写一行 JSON 并 fsync。返回序号或 -1。 */
long long changelog_append_locked(changelog_t *cl, const cl_record_t *r);

/* 读取最多 max 条记录（按序号升序），返回实际条数。 */
int changelog_read_all(changelog_t *cl, cl_record_t *out, int max);

/* 日志文件路径（验收脚本/测试核对用）。 */
const char *changelog_path(const changelog_t *cl);

#endif /* CHANGELOG_H */
