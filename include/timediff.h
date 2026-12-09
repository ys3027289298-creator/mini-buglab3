#ifndef TIMEDIFF_H
#define TIMEDIFF_H

#include <stdint.h>

/*
 * 时间点与时间差。
 *
 * 时间点统一表示为「自纪元起的整秒 + 秒内纳秒」。两个字段都是定宽整数
 * （int64_t / int32_t），与机器字长（32/64 位）、字节序、编译器无关，
 * 因此同一对时间点在两台机器上算出来的差值必然相同。
 *
 * 输入约定：nsec 在 [0, 999999999]。越界输入先经 tstamp_normalize() 规范。
 */
typedef struct {
    int64_t sec;
    int32_t nsec;
} tstamp_t;

/*
 * 规范化后的时间差（秒 + 秒内纳秒，nsec 恒在 [0, 999999999]）。
 * 负差值沿用 timespec 的向下取整约定：-0.2 s 表示为 {-1, 800000000}，
 * 因此 sec 可以直接当作「整秒部分」，nsec 永远是非负余数。
 */
typedef tstamp_t tsdur_t;

#define TIMEDIFF_NS_PER_SEC INT64_C(1000000000)

/*
 * b - a 的纳秒总数。b 在后（晚于 a）时为正，相等为 0，在前为负。
 *
 * 实现先得到一个带符号的整数秒差和纳秒差，再做一次借位，最后才乘
 * 1e9 —— 不把两侧各自整除后再相减。旧写法
 *   (b.sec - a.sec) * 1000 + (b.nsec - a.nsec) / 1000000
 * 会把同一秒内的 900 ms（两侧整除后都是 900）截成 0；这里同一秒内
 * dn 直接就是结果，跨秒时 dn 为负也能从 ds 的整秒里借。
 *
 * 全程 64 位整数、不经过 double。结果范围约 ±292 年；超出时饱和到
 * INT64_MAX / INT64_MIN，方向仍然正确。
 */
int64_t tstamp_diff_ns(tstamp_t a, tstamp_t b);

/* b - a 的规范化间隔，调用方不必自己再做一次除法与借位。 */
tsdur_t tstamp_diff(tstamp_t a, tstamp_t b);

/* 比较两个时间点（含纳秒）：a 早于 b 返回 -1，相等 0，晚于 1。 */
int tstamp_cmp(tstamp_t a, tstamp_t b);

/*
 * 把 nsec 规范到 [0, 999999999]，必要时向 sec 进位/借位。
 * 返回 1 表示成功，0 表示 sec 在调整时溢出（此时饱和到 INT64_MIN/MAX）。
 */
int tstamp_normalize(tstamp_t *t);

#endif
