#ifndef ALLOC0_H
#define ALLOC0_H

#include <stddef.h>

/*
 * alloc0 —— 零字节安全的快速分配器
 *
 * 契约（工单八条验收，见 verify/run.sh 与 tests/test_alloc0_accept.c）：
 *   1. n*elem == 0 时返回“不可写指针”：指向进程内一块只读保护区（每块
 *      地址唯一），对其首字节的写操作必被内核以 SIGSEGV/SIGBUS 拦截；
 *      若保护区映射失败则退化为返回 NULL（同样满足“返回空”）。
 *   2. 对零字节指针调用 free_n 立即安全返回，不调用 libc free，
 *      ASan/UBSan/TSan 下均无报告。
 *   3. n*elem >= 1 时返回的块至少可写 n*elem 个字节，返回指针 16 字节对齐。
 *   4. 零字节指针上的写操作必然失败（见 tests/test_alloc0_accept.c 的
 *      fork/信号探针与 tests/probe_alloc0.c 黑盒探针）。
 *   5. -O2 下 alloc_n/free_n 中位耗时 <= 30ns（tests/bench_alloc0.c 闸门）。
 *   6. 连续 1000 次零字节分配得到 1000 个互不相同的只读指针，
 *      没有任何一次写能落到块外（每次写都被故障探针捕获）。
 *   7. 字节档位从 0、1、2、…、4096 密档，到幂级/边界档直至 64MiB，
 *      每档都满足前四条。
 *   8. 对同尺寸块执行 free_n 后再次 alloc_n，保证拿到与刚释放块不同的
 *      地址（每尺寸类设深度 32 的 FIFO 隔离队列，刚释放的块不会立即被
 *      本类分配取回；隔离块随后轮转空闲栈回收复用，多线程交错下亦然）。
 *
 * 线程安全：普通路径用一把互斥锁保护类空闲栈/竞技场；零字节路径用
 * 原子递增的 bump 偏移，无锁。可在服务端多线程写路径上直接使用。
 */

/* 按 n 个元素、每元素 elem 字节分配；请求字节数 = (size_t)n * elem。 */
void *alloc_n(unsigned n, unsigned elem);

/* 释放 alloc_n / alloc_bytes 返回的指针；NULL 与零字节保护区指针均安全。 */
void free_n(void *p);

/* 以字节为单位的等价入口（alloc_n(n, elem) == alloc_bytes((size_t)n*elem)）。 */
void *alloc_bytes(size_t bytes);

/* 返回块的可用容量（>= 请求字节数）；零字节保护区指针返回 0。 */
size_t alloc0_usable_size(const void *p);

/*
 * 校验一个在用块的头部与尾部金丝雀。
 * 返回 0 表示完好；非 0 表示检测到越界写/头部破坏（同时累加内部计数）。
 * 对 NULL、零字节保护区指针返回 0（零块无 payload，写故障由页权限保证）。
 */
int alloc0_check_block(const void *p);

/* 指针是否来自零字节只读保护区。 */
int alloc0_is_zero_sentinel(const void *p);

/* 诊断计数（单调递增，线程安全）。 */
unsigned long long alloc0_alloc_count(void);
unsigned long long alloc0_free_count(void);
unsigned long long alloc0_zero_count(void);
unsigned long long alloc0_overflow_count(void);

#endif /* ALLOC0_H */
