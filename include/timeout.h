#ifndef TIMEOUT_H
#define TIMEOUT_H

#include <stdint.h>
#include "timediff.h"

/*
 * 服务端超时判定：把「开始时间点、结束时间点」交给时间相减，拿到的
 * 纳秒间隔直接与预算比较，不再自己拆秒/纳秒，也不再先把两侧各自整除。
 *
 * 旧做法（秒差 * 1000 + 两侧纳秒各自整除后的差）在同一秒内把 900 ms
 * 算成 0，于是已经超了预算的请求被当成「瞬间返回」；只有真跨秒时才
 * 勉强正确。requests 表里落的就是这里的结论，短请求的耗时显示也被
 * 截成了 0。
 */
typedef enum {
    TIMEOUT_WITHIN = 0,   /* 未超预算（正好等于预算也算在预算内） */
    TIMEOUT_EXCEEDED = 1, /* 超过预算 */
    TIMEOUT_INVALID = 2   /* 参数非法：纳秒越界或结束点早于开始点 */
} timeout_verdict_t;

/* 预算：毫秒（0 表示必须立即完成） */
typedef struct {
    uint32_t ms;
} deadline_t;

/*
 * 判定 b 相对 a 是否超时，并把耗时（纳秒，恒非负）写到 *elapsed_ns
 * （可为 NULL）。间隔恒用 tstamp_diff_ns 计算。
 */
timeout_verdict_t timeout_check(tstamp_t start, tstamp_t end, deadline_t budget,
                                int64_t *elapsed_ns);

/*
 * 反向换算：把「已用掉的时间」折算成剩余预算（毫秒，向下取整，钳到 >= 0）。
 * 前端展示剩余预算用；判定仍以纳秒为准。
 */
uint32_t timeout_remaining_ms(deadline_t budget, int64_t elapsed_ns);

#endif
