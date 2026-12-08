#include <stdio.h>
#include "divzero.h"

/*
 * 验收四：配置校验的越界检查。
 * 上游把份数配成零时，校验不仅要查"是不是数字"，还要查取值范围；
 * 校验通过的配置要能直接驱动服务端分摊。
 */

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

    int out = -1;

    /* 合法：覆盖份数从 1 到几百。 */
    CHECK(parse_parts_config("1", &out) == CFG_OK && out == 1);
    CHECK(parse_parts_config("100", &out) == CFG_OK && out == 100);
    CHECK(parse_parts_config("500", &out) == CFG_OK && out == 500);
    CHECK(parse_parts_config("1000", &out) == CFG_OK && out == 1000);
    CHECK(parse_parts_config("007", &out) == CFG_OK && out == 7);

    /* 事故配置：零是数字，但超出合法范围，必须被拦。 */
    CHECK(parse_parts_config("0", &out) == CFG_OUT_OF_RANGE);
    CHECK(parse_parts_config("-1", &out) == CFG_OUT_OF_RANGE);
    CHECK(parse_parts_config("-100", &out) == CFG_OUT_OF_RANGE);
    CHECK(parse_parts_config("1001", &out) == CFG_OUT_OF_RANGE);
    CHECK(parse_parts_config("99999999999999999999999", &out) == CFG_OUT_OF_RANGE);

    /* 不是数字。 */
    CHECK(parse_parts_config("", &out) == CFG_NOT_NUMBER);
    CHECK(parse_parts_config("-", &out) == CFG_NOT_NUMBER);
    CHECK(parse_parts_config("+", &out) == CFG_NOT_NUMBER);
    CHECK(parse_parts_config("12a", &out) == CFG_NOT_NUMBER);
    CHECK(parse_parts_config("3.5", &out) == CFG_NOT_NUMBER);
    CHECK(parse_parts_config(" 12", &out) == CFG_NOT_NUMBER);
    CHECK(parse_parts_config("12 ", &out) == CFG_NOT_NUMBER);
    CHECK(parse_parts_config("0x10", &out) == CFG_NOT_NUMBER);
    CHECK(parse_parts_config(NULL, &out) == CFG_NULL);

    /* 失败时不得改动输出参数。 */
    out = 42;
    CHECK(parse_parts_config("0", &out) == CFG_OUT_OF_RANGE && out == 42);
    CHECK(parse_parts_config("abc", &out) == CFG_NOT_NUMBER && out == 42);

    /* 端到端：上游配置 -> 校验 -> 服务端分摊 -> 各份落结算表。 */
    int parts = 0;
    CHECK(parse_parts_config("250", &parts) == CFG_OK && parts == 250);
    settlement_entry_t entries[250];
    CHECK(split_settlement(10000, parts, entries) == 0);
    CHECK(entries[0].share_amount == 40 && entries[249].share_amount == 40);

    /* 越界配置（含零份数）根本进不了分摊。 */
    CHECK(parse_parts_config("0", &parts) != CFG_OK);

    if (fails) {
        printf("config validation: %d FAIL\n", fails);
        return 1;
    }
    printf("config validation: PASS (numeric + range checks, zero parts rejected)\n");
    return 0;
}
