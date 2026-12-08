#include "divzero.h"

#include <limits.h>

int safe_div(long num, long denom, long *out) {
    /* 全模块只在这里判一次分母为零，调用方不再判。 */
    if (denom == 0)
        return 0;
    /* 有符号最小值取负会溢出，单独挡掉。 */
    if (num == LONG_MIN && denom == -1)
        return 0;
    if (out == NULL)
        return 0;
    *out = num / denom;
    return 1;
}

long per_share(long total, int parts) {
    long q;
    if (!safe_div(total, (long)parts, &q))
        return 0;
    return q;
}

int percent(long part, long total) {
    long q;
    /* 与旧实现同样的整型运算顺序，只把除法换成统一入口；total 为 0 时返回 0。 */
    if (!safe_div(part * 100, total, &q))
        return 0;
    return (int)q;
}

cfg_status_t parse_parts_config(const char *s, int *out) {
    long v = 0;
    int neg = 0;

    if (s == NULL)
        return CFG_NULL;
    /* 必须是十进制整数：可选一个正负号，后面全是数字，且至少一位。 */
    if (*s == '+' || *s == '-') {
        neg = (*s == '-');
        s++;
    }
    if (*s == '\0')
        return CFG_NOT_NUMBER;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '9')
            return CFG_NOT_NUMBER;
        /* 一边累加一边封顶，任何输入都不会溢出 long。 */
        if (v > (LONG_MAX - 9) / 10)
            return CFG_OUT_OF_RANGE;
        v = v * 10 + (*p - '0');
    }
    if (neg)
        v = -v;
    if (v < MIN_PARTS || v > MAX_PARTS)
        return CFG_OUT_OF_RANGE;
    if (out != NULL)
        *out = (int)v;
    return CFG_OK;
}

int split_settlement(long total, int parts, settlement_entry_t *entries) {
    long share;

    if (entries == NULL)
        return -1;
    /* 零份数在配置校验就该被拦下，这里是运行时的最后一道，统一走 safe_div。 */
    if (!safe_div(total, (long)parts, &share))
        return -1;
    for (int i = 0; i < parts; i++)
        entries[i].share_amount = share;
    return 0;
}
