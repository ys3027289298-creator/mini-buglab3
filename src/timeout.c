#include "timeout.h"

timeout_verdict_t timeout_check(tstamp_t start, tstamp_t end, deadline_t budget,
                                int64_t *elapsed_ns) {
    if (start.nsec < 0 || start.nsec >= TIMEDIFF_NS_PER_SEC ||
        end.nsec < 0 || end.nsec >= TIMEDIFF_NS_PER_SEC)
        return TIMEOUT_INVALID;

    int64_t ns = tstamp_diff_ns(start, end);
    if (elapsed_ns) *elapsed_ns = ns;

    /* 结束点早于开始点：视为非法，而不是「负的耗时一定超时」 */
    if (ns < 0) return TIMEOUT_INVALID;

    /* 预算换算成纳秒再比较。ms 是 uint32，乘 1e6 最大约 4.3e15，在 int64
     * 内不会溢出；边界（正好等于预算）仍算在预算内。 */
    int64_t limit = (int64_t)budget.ms * INT64_C(1000000);
    return ns <= limit ? TIMEOUT_WITHIN : TIMEOUT_EXCEEDED;
}

uint32_t timeout_remaining_ms(deadline_t budget, int64_t elapsed_ns) {
    int64_t limit = (int64_t)budget.ms * INT64_C(1000000);
    if (elapsed_ns >= limit) return 0;
    if (elapsed_ns < 0) elapsed_ns = 0;
    return (uint32_t)((limit - elapsed_ns) / INT64_C(1000000));
}
