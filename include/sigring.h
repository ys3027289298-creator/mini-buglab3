#ifndef SIGRING_H
#define SIGRING_H

/*
 * 单消费者、多生产者（SC/MP）无锁环形缓冲。
 *
 * 生产者侧只有 sigring_reserve/sigring_commit 两个函数，设计为可在信号
 * 处理器内调用：仅使用 C11 无锁原子操作（x86_64 上落成 lock 前缀指令），
 * 不拿锁、不分配、不格式化、不调用任何 libc 函数。两个函数用 noinline
 * 固定符号，便于 objdump 审计处理器内的调用清单。
 *
 * 容量必须是 2 的幂；满了直接计入 dropped 并返回空槽，生产者绝不阻塞。
 */

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* 一次信号事件的最小现场。字段名刻意避开 glibc 的 si_pid/si_addr 宏。 */
typedef struct sig_event {
    int      signo;      /* 信号号 */
    int      code;       /* siginfo_t.si_code */
    pid_t    sender_pid; /* siginfo_t.si_pid */
    uid_t    sender_uid; /* siginfo_t.si_uid */
    void    *fault_addr; /* siginfo_t.si_addr */
    uint64_t tsc_enter;  /* 处理器入口 rdtsc */
    uint64_t tsc_leave;  /* 提交前 rdtsc */
} sig_event_t;

typedef struct sig_slot {
    _Atomic uint64_t ready; /* 0=空槽/已消费，1=已填充待消费 */
    sig_event_t      ev;
} sig_slot_t;

/* 延迟直方图：4ns 一桶，共 512 桶，超出部分进溢出桶 */
#define SIGRING_HIST_BUCKETS      512u
#define SIGRING_HIST_NS_PER_BUCKET 4u
#define SIGRING_HIST_MAX_NS \
    (SIGRING_HIST_BUCKETS * SIGRING_HIST_NS_PER_BUCKET)

typedef struct sigring {
    _Atomic uint64_t head;             /* 下一个待预留槽位（生产者 CAS） */
    _Atomic uint64_t tail;             /* 下一个待消费槽位（消费者独写） */
    _Atomic uint64_t dropped;          /* 缓冲满导致的丢弃数 */
    _Atomic uint64_t total;            /* 处理器调用总次数（那一次自增） */
    _Atomic uint64_t drop_cycles_sum;  /* 丢弃路径 TSC 周期累计 */
    uint32_t         cap;
    uint32_t         mask;
    uint64_t         tsc_hz;           /* TSC 频率，周期换算纳秒用 */

    /* 以下字段只有消费者线程读写，无需原子 */
    uint64_t consumed;
    uint64_t cyc_min;
    uint64_t cyc_max;
    uint64_t cyc_sum;
    uint64_t hist[SIGRING_HIST_BUCKETS + 1]; /* 最后一个是溢出桶 */
    sig_slot_t *slots;
} sigring_t;

typedef struct sigring_snapshot {
    uint64_t total;
    uint64_t consumed;
    uint64_t dropped;
    uint64_t drop_cycles_sum;
    uint64_t cyc_min;
    uint64_t cyc_max;
    uint64_t cyc_sum;
    uint64_t tsc_hz;
    uint64_t fill;      /* 快照瞬间的占用槽位 */
    uint32_t cap;
} sigring_snapshot_t;

/* 启动期初始化（非处理器上下文，允许分配在外层提前完成） */
void sigring_init(sigring_t *r, sig_slot_t *slots, uint32_t cap,
                  uint64_t tsc_hz);

/* ---- 处理器侧：异步信号安全，禁止加入任何 libc 调用 ---- */

/* 预留一个槽位；缓冲满时计入 dropped 并返回 NULL，绝不阻塞/自旋 */
sig_slot_t *sigring_reserve(sigring_t *r) __attribute__((noinline));

/* 填充完成后提交，单条 release 存储 */
void sigring_commit(sig_slot_t *s) __attribute__((noinline));

/* ---- 主循环侧：普通上下文，无信号安全约束 ---- */

/* 非阻塞地弹出至多 max 条已就绪事件，返回弹出条数；遇到未就绪槽即停 */
size_t sigring_drain(sigring_t *r, sig_event_t *out, size_t max);

/* 消费者记录一条事件的处理器耗时（由事件内 TSC 戳换算） */
void sigring_record_latency(sigring_t *r, const sig_event_t *ev);

/* 分位数：p 为千分位（999 表示 p99.9），单位纳秒 */
uint32_t sigring_percentile_ns(const sigring_t *r, uint32_t p);

uint64_t sigring_cycles_to_ns(const sigring_t *r, uint64_t cycles);

void sigring_snapshot(const sigring_t *r, sigring_snapshot_t *s);

#endif
