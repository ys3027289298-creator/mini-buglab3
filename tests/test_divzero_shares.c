#include <stdio.h>
#include "divzero.h"

/*
 * 验收二：正常份数的逐份比对。
 * 份数从 1 到几百，每份金额都与独立参照式 total / parts 逐份比对；
 * 同时覆盖 percent 与结算表落库的各份金额。
 */

static int fails;

#define CHECK(cond) do {                                    \
    if (!(cond)) {                                          \
        printf("FAIL %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
        fails++;                                            \
    }                                                       \
} while (0)

int main(void) {
    setbuf(stdout, NULL);

    const long totals[] = {0, 1, 7, 99, 100, 1000, 999983, -100, 1234567};
    const int n_totals = (int)(sizeof(totals) / sizeof(totals[0]));

    for (int parts = 1; parts <= 500; parts++) {
        for (int t = 0; t < n_totals; t++) {
            long total = totals[t];
            long want = total / parts;

            CHECK(per_share(total, parts) == want);

            /* 参照式与旧实现同序：先乘 100 再除，total 取小值避免乘法溢出。 */
            long bounded = total < 0 ? -total : total;
            bounded %= 100000;
            int pwant = (int)(bounded * 100 / (long)parts);
            CHECK(percent(bounded, (long)parts) == pwant);

            settlement_entry_t entries[MAX_PARTS];
            CHECK(split_settlement(total, parts, entries) == 0);
            for (int i = 0; i < parts; i++)
                CHECK(entries[i].share_amount == want);
        }
    }

    /* 带余数时余数不进任何一份，与整型除法行为一致。 */
    CHECK(per_share(100, 3) == 33);
    settlement_entry_t e3[3];
    CHECK(split_settlement(100, 3, e3) == 0);
    CHECK(e3[0].share_amount == 33 && e3[1].share_amount == 33 && e3[2].share_amount == 33);

    if (fails) {
        printf("per-share comparison: %d FAIL\n", fails);
        return 1;
    }
    printf("per-share comparison: PASS (parts 1..500, %d totals, each share matched)\n", n_totals);
    return 0;
}
