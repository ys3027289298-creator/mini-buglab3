#ifndef LOCKORDER_H
#define LOCKORDER_H

#include <pthread.h>

/*
 * 配置变更的两把层级锁（buglab 的 lockorder 核心）。
 *
 * 锁持有层级（全局唯一合法顺序，必须不成环）：
 *
 *   层级 1  A = t->a   （外层/第一把子锁，对应“网络配置”子系统）
 *   层级 2  B = t->b   （内层/第二把子锁，对应“存储配置”子系统）
 *
 *   合法边：A -> B（仅混合变更路径，经 lock_ab() 按序获取）
 *   合法边：A、B 各自也可单独获取（lock_a_only / lock_b_only）
 *   反向 B -> A 只允许出现在 lock_ba() 这个“反序对照原语”里，
 *   生产变更路径严禁调用——它与 A->B 相遇就构成 ABBA 等待环。
 *
 * 修复方案：拆内层（不使用可重入锁）。
 *   - 加锁只发生在外层入口（lock_ab / lock_a_only / lock_b_only）；
 *   - 内层执行体一律以 `_held` 后缀命名，名字与注释共同声明前提：
 *     调用者必须已经持有相应锁，函数内部【不得】再次加锁。
 *   这样非递归普通互斥锁上不可能出现“同一线程重入同一把锁”的自死锁，
 *   也不会像可重入锁那样把重入掩盖掉、让后续新路径继续照着重入写。
 */
typedef struct {
    pthread_mutex_t a; /* 层级 A（order=1），普通非递归锁 */
    pthread_mutex_t b; /* 层级 B（order=2），普通非递归锁 */
    long            work_count; /* 由 held 内层体维护的受保护计数 */
} two_locks_t;

/* 初始化两把普通（非递归）互斥锁。 */
void two_init(two_locks_t *t);
/* 销毁锁（调用方须确保没有线程持有）。 */
void two_destroy(two_locks_t *t);

/* 外层加锁入口：调用者不持有任何锁。按固定层级 A -> B 获取两把锁。 */
void lock_ab(two_locks_t *t);
/* 外层加锁入口：只获取层级 A（单类 A 变更）。 */
void lock_a_only(two_locks_t *t);
/* 外层加锁入口：只获取层级 B（单类 B 变更）。 */
void lock_b_only(two_locks_t *t);

/* 释放与 lock_ab 配对的两把锁，按逆序 B -> A。 */
void unlock_ab(two_locks_t *t);
void unlock_a(two_locks_t *t);
void unlock_b(two_locks_t *t);

/* 历史反序原语 B -> A：仅用于层级成环检查的对照/演示，生产路径禁用。 */
void lock_ba(two_locks_t *t);
void unlock_ba(two_locks_t *t);

/*
 * 内层执行体（拆内层后的无锁核心）——混合路径。
 *
 * 前提 PRECONDITION（`_held` 后缀即契约）：
 *   调用者已通过 lock_ab() 按 A -> B 顺序同时持有 t->a 与 t->b。
 * 本函数不获取、也不释放任何锁；因此被外层路径嵌套调用不会重入自锁。
 * 违反前提（未持锁调用）属于契约错误，不受支持。
 */
void nest_step_ab_held(two_locks_t *t);

/*
 * 内层执行体——单 A 路径。
 * 前提 PRECONDITION：调用者已通过 lock_a_only() 持有 t->a（层级 A）。
 * 本函数同样不加锁；它不得假设 t->b 也被持有。
 */
void nest_step_a_held(two_locks_t *t);

/*
 * 混合变更的完整外层走完路径：
 *   lock_ab()（唯一加锁点，A->B）
 *   -> nest_step_ab_held()（内层，前提已满足，不再走加锁函数）
 *   -> unlock_ab()（逆序释放）
 *
 * 修复前的 nest_locked() 在已持有 a、b 后又调用同一个 lock_ab()，
 * 对非递归的 t->a 二次加锁 -> 压测数分钟后自死锁。
 */
void nest_locked(two_locks_t *t);

/* 读取内层体累计的工作次数（测试/验收用）。 */
long two_work_count(const two_locks_t *t);

#endif /* LOCKORDER_H */
