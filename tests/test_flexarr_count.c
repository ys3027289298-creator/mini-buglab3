/*
 * 验收二：元素个数的遍历比对。
 * 上层遍历用的个数必须与分配时给的一致；头被写坏之后，
 * 遍历边界不能跟着错——接口必须拒绝，而不是按坏边界读出界。
 */
#include <stdio.h>
#include "flexarr.h"

static int fails = 0;

#define CHECK(cond, label) do { \
    if (!(cond)) { printf("count: FAIL %s\n", label); fails = 1; } \
} while (0)

int main(void) {
    setbuf(stdout, NULL);
    const unsigned n = 64;
    msg_t *m = msg_new(n);
    if (!m) { printf("count: alloc failed\n"); return 1; }
    for (unsigned i = 0; i < n; i++) msg_set(m, i, (int)i);

    long s = 0;
    /* 个数一致：正常遍历 */
    CHECK(msg_sum(m, n, &s) == 0 && s == (long)(n - 1) * n / 2, "sum with matching n");
    /* 个数与分配时不一致：拒绝遍历 */
    CHECK(msg_sum(m, n - 1, &s) != 0, "sum with n-1 rejected");
    CHECK(msg_sum(m, n + 1, &s) != 0, "sum with n+1 rejected");
    CHECK(msg_sum(m, MSG_MAX_N, &s) != 0, "sum with MSG_MAX_N rejected");

    /* 头被写坏（n 被改成别的合法值）：遍历边界不能跟着错 */
    m->n = MSG_MAX_N; /* 模拟头部被踩 */
    CHECK(msg_sum(m, n, &s) != 0, "corrupted header n: sum rejected");
    CHECK(msg_len(m) == n || msg_len(m) == 0 || msg_len(m) == MSG_MAX_N, "len after corrupt n");
    m->n = n; /* 恢复 */

    /* 头被写坏（magic 被踩）：一切读写拒绝，len 归 0 */
    m->magic = 0xdeadbeefu;
    CHECK(msg_len(m) == 0, "corrupted magic: len 0");
    CHECK(msg_sum(m, n, &s) != 0, "corrupted magic: sum rejected");
    CHECK(msg_set(m, 0, 1) != 0, "corrupted magic: set rejected");
    int v = 0;
    CHECK(msg_get(m, 0, &v) != 0, "corrupted magic: get rejected");
    m->magic = 0x4D534731u; /* 恢复 */

    /* 恢复后消息仍可用，数据没丢 */
    CHECK(msg_sum(m, n, &s) == 0 && s == (long)(n - 1) * n / 2, "sum after header restore");

    msg_free(m);
    printf("flexarr_count: %s\n", fails ? "FAIL" : "PASS");
    return fails;
}
