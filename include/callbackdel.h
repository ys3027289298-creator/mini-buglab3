/*
 * callbackdel.h —— 可安全删除的服务端事件回调注册表
 *
 * 旧实现（基线 1d8eef6）只有一张定长数组和一个裸遍历：
 *   - cbs_fire 直接按 c->n 下标遍历，回调里删除自己会移动/缩减表项，
 *     导致漏调后面的回调，或让同一个槽位被遍历两次（二次执行）；
 *   - 删除与派发之间没有任何同步，删除方释放上下文后，正在执行的回调
 *     手里的 ctx 变成悬垂指针（ASan 报 use-after-free，不开工具时读到
 *     的是已被回收复用的内容）。
 *
 * 本头文件给出重做后的契约。核心机制见 src/callbackdel.c 顶部说明：
 *   1. 每个条目有 ACTIVE -> DELETED 原子状态机，删除是一次 O(1) 的
 *      状态翻转 + 摘活动表 + 入回收队列，不等待在飞调用；
 *   2. 派发/单播在注册表锁内把“活动条目”快照出来并持有强引用，锁外
 *      调用；所以删除的线性化点之后不可能再有新调用开始，而快照中
 *      已经开始的调用可以跑完，期间条目与 ctx 不会被释放；
 *   3. 删除用带代次的句柄编码槽位，重复删除 / 删除未知 id 一律返回
 *      CBS_E_NOTFOUND，第二次删除必然失败；
 *   4. 已删除条目进入回收队列，由 cbs_reap（对应定时任务的批处理）
 *      在引用归零后批量释放上下文；没有在飞调用时下一批立即回收，
 *      有在飞调用时等最后一个调用退出后再回收。
 */
#ifndef CALLBACKDEL_H
#define CALLBACKDEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 返回码 */
typedef enum {
    CBS_OK          = 0,   /* 成功 */
    CBS_E_PARAM     = -1,  /* 参数非法（空指针、id=0 等） */
    CBS_E_NOMEM     = -2,  /* 内存不足 */
    CBS_E_FULL      = -3,  /* 槽位上限（cbs_new 的容量与上限） */
    CBS_E_NOTFOUND  = -4,  /* id 不存在：从未注册，或已删除（重复删除） */
    CBS_E_TIMEOUT   = -5,  /* 等待在飞派发超时 */
    CBS_E_STATE     = -6   /* 状态冲突（如持久化恢复时目标槽位已占用） */
} cbs_result_t;

typedef void (*cbs_fn)(int event_id, void *ctx);
/* 上下文回收钩子：条目最终回收时调用，可为 NULL（ctx 由调用方自管） */
typedef void (*cbs_dtor)(void *ctx);

typedef struct cbs_reg cbs_reg;

/* 条目生命周期状态，供状态接口 / 前端 / 验收读取 */
typedef enum {
    CBS_ST_ACTIVE    = 0,  /* 在活动表中，事件路径可派发 */
    CBS_ST_DELETED   = 1,  /* 已删除，等待在飞调用结束后批量回收 */
    CBS_ST_RECLAIMED = 2   /* 已回收（仅在统计/持久化层可见，库内条目已释放） */
} cbs_state_t;

/* 创建注册表。capacity_hint 是预期同时存活的回调数（1..10000 均可），
 * 内部按 2 的幂预分配槽位表；传 0 从 64 起步并按需增长。 */
cbs_reg *cbs_new(size_t capacity_hint);

/* 销毁注册表：会先尽力等待在飞派发结束，再释放全部条目与回收队列。
 * 正常使用时应先停掉所有派发线程并 join，再调用本函数。 */
void cbs_destroy(cbs_reg *r);

/* 注册回调。成功返回 CBS_OK，*id_out 写出非 0 句柄；id 带槽位代次，
 * 同一槽位复用后旧句柄立即失效。dtor 为 NULL 时不接管 ctx 生命周期。 */
int cbs_add(cbs_reg *r, cbs_fn fn, void *ctx, cbs_dtor dtor, uint64_t *id_out);

/* 持久化恢复用：按数据库里保存的原句柄把条目装回指定槽位/代次。
 * 仅用于进程重启后重放回调表；普通注册请用 cbs_add。 */
int cbs_restore(cbs_reg *r, uint64_t id, cbs_fn fn, void *ctx, cbs_dtor dtor);

/* 删除回调（题目核心操作）。
 * 成功返回 CBS_OK；对同一 id 的第二次删除、或删除未知 id，返回
 * CBS_E_NOTFOUND（即“删两次时第二次必须失败”）。
 * 删除不阻塞等待在飞调用，也不释放上下文：状态翻转后该 id 永远不会
 * 再被派发；正在执行的调用凭强引用把上下文用到返回；回收交给
 * cbs_reap 的批处理。 */
int cbs_remove(cbs_reg *r, uint64_t id);

/* 事件路径广播：快照当前全部 ACTIVE 回调，锁外逐个调用。
 * 返回本次发起的调用数。快照语义保证：一次广播中每个条目至多调用一次，
 * 广播期间被删除的快照条目仍会跑完这一次，不会因遍历/缩表而二次执行
 * 或漏调。 */
size_t cbs_emit(cbs_reg *r, int event_id);

/* 按 id 单播一次（服务端也可按订阅精确投递）。id 已删除/未知时
 * 返回 CBS_E_NOTFOUND 且不调用。成功调用返回 CBS_OK。 */
int cbs_call_id(cbs_reg *r, uint64_t id, int event_id);

/* 批量回收（定时任务的库内入口）：每批最多 max 个（max=0 用默认 256）。
 * 队列中仍有在飞引用的条目留到下一批；引用归零的条目调用 dtor 并释放。
 * 返回本批实际回收的条目数。 */
size_t cbs_reap(cbs_reg *r, size_t max);

/* 等待所有在飞派发结束（测试/优雅关闭用）。timeout_ns 传 0 表示只查一次。
 * 超时返回 CBS_E_TIMEOUT。 */
int cbs_drain(cbs_reg *r, uint64_t timeout_ns);

/* ---- 观测与对账（供接口、前端状态、验收断言） ---- */
size_t   cbs_active_count(cbs_reg *r);    /* ACTIVE 条目数 */
size_t   cbs_queued_count(cbs_reg *r);    /* 已删除待回收条目数 */
uint64_t cbs_inflight_count(cbs_reg *r);  /* 此刻正在回调里执行的调用数 */
uint64_t cbs_done_count(cbs_reg *r);      /* 累计已完成的调用数 */
uint64_t cbs_started_count(cbs_reg *r);    /* 累计已发起的调用数 */
uint64_t cbs_removed_count(cbs_reg *r);    /* 累计成功删除次数 */
uint64_t cbs_reclaimed_count(cbs_reg *r);  /* 累计回收条目数 */

/* 查询单条状态与累计调用次数；state_out/runs_out 均可为 NULL。
 * 条目已回收且槽位清空后返回 CBS_E_NOTFOUND。 */
int cbs_status(cbs_reg *r, uint64_t id, int *state_out, uint64_t *runs_out);

/* 单调时钟纳秒（验收计时与服务端时间戳共用） */
uint64_t cbs_now_ns(void);

#ifdef __cplusplus
}
#endif

#endif /* CALLBACKDEL_H */
