#include <stdio.h>
#include "divzero.h"

/* 验收一：零份数 / 零分母的返回检查——返回失败约定，进程不得崩溃。 */

static int fails;

#define CHECK(cond) do {                                    \
    if (cond) {                                             \
        printf("ok   %s\n", #cond);                         \
    } else {                                                \
        printf("FAIL %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
        fails++;                                            \
    }                                                       \
} while (0)

int main(void) {
    setbuf(stdout, NULL);

    /* 原崩溃点：分摊时份数为零。 */
    CHECK(per_share(100, 0) == 0);
    CHECK(per_share(-7, 0) == 0);

    /* 原缺陷：判了分子没判分母，分母为零才是崩溃点。 */
    CHECK(percent(0, 0) == 0);
    CHECK(percent(30, 0) == 0);

    /* 统一除法入口自身的失败约定：返回 0，且不写 out。 */
    long out = 12345;
    CHECK(safe_div(100, 0, &out) == 0);
    CHECK(out == 12345);
    CHECK(safe_div(0, 0, &out) == 0);

    /* 成功路径仍然返回 1 并产出商。 */
    CHECK(safe_div(100, 4, &out) == 1 && out == 25);

    /* 结算入口：零份数 / 空表都返回 -1，不写内存。 */
    settlement_entry_t entries[4] = {0};
    CHECK(split_settlement(100, 0, entries) == -1);
    CHECK(split_settlement(100, 4, NULL) == -1);

    if (fails) {
        printf("zero-denominator: %d FAIL\n", fails);
        return 1;
    }
    printf("zero-denominator: PASS (no crash, failures returned)\n");
    return 0;
}
