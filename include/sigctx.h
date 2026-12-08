#ifndef SIGCTX_H
#define SIGCTX_H

#include <stdint.h>

#include "sigring.h"

/*
 * 信号处理器与主循环的分界：
 *  - 处理器内：一次原子自增 + 无锁环形缓冲入队（见 sigring.c），
 *    时间戳用 rdtsc 内嵌汇编；不拿锁、不分配、不格式化、不调 libc。
 *  - 主循环：sigring_drain 取出事件后再做格式化、记日志、写库。
 */

/* 分配环形缓冲并校准 TSC（必须在 install_counter 之前、普通上下文调用） */
void sigctx_init(uint32_t cap);

/* 装信号处理器（未显式 sigctx_init 时用默认容量兜底，保持旧接口可用） */
void install_counter(void);

/* 处理器调用总次数（即那一次自增的值） */
int signal_count(void);

/* 触发一次 SIGUSR1 */
void raise_signal(void);

/* 主循环取得环形缓冲引用以消费事件/读统计 */
sigring_t *sigctx_ring(void);

/* 带编译屏障的 rdtsc，处理器与校准共用；noinline 固定符号便于审计 */
uint64_t tsc_read(void) __attribute__((noinline));

/* 用 CLOCK_MONOTONIC 标定 TSC 频率（Hz），约耗时 50ms */
uint64_t tsc_calibrate(void);

#endif
