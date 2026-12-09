#include "timecmp.h"

/*
 * 旧实现只比了年份：同一年里先后完全分不出来，只有跨年时结论才对。
 * 按日历字段从大到小逐级比较即可。字段值本身在 ts_t 里各占一格，
 * 秒级以下（毫秒/纳秒）由 timediff 的 tstamp_t 承担。
 */
int ts_before(const ts_t *a, const ts_t *b) {
    if (a->year   != b->year)   return a->year   < b->year;
    if (a->month  != b->month)  return a->month  < b->month;
    if (a->day    != b->day)    return a->day    < b->day;
    if (a->hour   != b->hour)   return a->hour   < b->hour;
    if (a->minute != b->minute) return a->minute < b->minute;
    return a->second < b->second;
}
