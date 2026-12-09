#include <stdio.h>
#include "timecmp.h"

/*
 * ts_before 原来只比年份：同一年里所有时间点都被判成「不早于」。
 * 这里对同一年内的每个日历字段各给一组对照，跨年仍然覆盖。
 */
static int check(const char *what, ts_t a, ts_t b, int expect) {
    int got = ts_before(&a, &b);
    printf("timecmp: %-38s before=%d (expect %d) %s\n", what, got, expect,
           got == expect ? "PASS" : "FAIL");
    return got == expect;
}

int main(void) {
    setbuf(stdout, NULL);
    int fail = 0;

    fail += !check("same year, 30 s apart",
                   (ts_t){2026, 3, 5, 10, 0, 0},
                   (ts_t){2026, 3, 5, 10, 0, 30}, 1);
    fail += !check("same year, 30 s later",
                   (ts_t){2026, 3, 5, 10, 0, 30},
                   (ts_t){2026, 3, 5, 10, 0, 0}, 0);
    fail += !check("same year, one month apart",
                   (ts_t){2026, 3, 5, 10, 0, 0},
                   (ts_t){2026, 4, 5, 10, 0, 0}, 1);
    fail += !check("same year, one day apart",
                   (ts_t){2026, 3, 5, 10, 0, 0},
                   (ts_t){2026, 3, 6, 10, 0, 0}, 1);
    fail += !check("same year, one hour apart",
                   (ts_t){2026, 3, 5, 10, 0, 0},
                   (ts_t){2026, 3, 5, 11, 0, 0}, 1);
    fail += !check("same year, one minute apart",
                   (ts_t){2026, 3, 5, 10, 0, 0},
                   (ts_t){2026, 3, 5, 10, 1, 0}, 1);
    fail += !check("identical timestamps",
                   (ts_t){2026, 3, 5, 10, 0, 0},
                   (ts_t){2026, 3, 5, 10, 0, 0}, 0);
    fail += !check("year diff, c before d",
                   (ts_t){2026, 12, 31, 23, 59, 59},
                   (ts_t){2027, 1, 1, 0, 0, 0}, 1);
    fail += !check("year diff, later before earlier",
                   (ts_t){2027, 1, 1, 0, 0, 0},
                   (ts_t){2026, 12, 31, 23, 59, 59}, 0);

    /* 同一年里每个字段都比一遍：任意字段更早就必须判 1 */
    ts_t base = {2026, 6, 15, 12, 30, 45};
    ts_t older[6] = {
        {2026, 5, 15, 12, 30, 45},
        {2026, 6, 14, 12, 30, 45},
        {2026, 6, 15, 11, 30, 45},
        {2026, 6, 15, 12, 29, 45},
        {2026, 6, 15, 12, 30, 44},
        {2025, 12, 31, 23, 59, 59},
    };
    for (int i = 0; i < 6; i++)
        fail += !check("field-wise earlier", older[i], base, 1);

    /* 全序自洽：按基准点递增排一列，两两都比较一次 */
    ts_t seq[7];
    for (int i = 0; i < 7; i++) {
        seq[i] = base;
        seq[i].second += (i < 6 ? i : 0);
        if (i == 6) { seq[i] = base; seq[i].day += 1; }
    }
    int ord_bad = 0;
    for (int i = 0; i < 7; i++)
        for (int j = 0; j < 7; j++) {
            int want = i < j, got = ts_before(&seq[i], &seq[j]);
            if (got != want) ord_bad++;
        }
    printf("timecmp: total order 7x7 pairs %s\n", ord_bad ? "FAIL" : "PASS");
    fail += (ord_bad != 0);

    printf("timecmp: %s\n", fail ? "FAIL" : "PASS");
    return fail ? 1 : 0;
}
