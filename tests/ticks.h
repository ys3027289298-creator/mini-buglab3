#ifndef STACKRET_TICKS_H
#define STACKRET_TICKS_H

#include <stdint.h>

/* 序列化后的 TSC 读数（无 TSC 的平台上退化为 CLOCK_MONOTONIC 纳秒）；
 * 始终用 -O2 单独编译，排除测量代码自身的 -O0 噪声。 */
uint64_t ticks_now(void);

/* 连续两次 ticks_now 的空转开销（周期），用于从样本中扣除 */
uint64_t ticks_overhead(void);

/* 校准 TSC 频率（Hz）；失败返回 0 */
uint64_t tsc_frequency_hz(void);

#endif /* STACKRET_TICKS_H */
