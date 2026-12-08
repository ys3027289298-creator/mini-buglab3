/*
 * 验收一：全区间越界检查。
 * 元素个数 n 从 1 取到 300，每条消息都写头、写满 body、读回校验；
 * 在 MODE=asan 下跑，任何一处越界都会被 sanitizer 抓住。
 * 同时验证 n=0 与 n>300 被拒绝。
 */
#include <stdio.h>
#include "flexarr.h"

int main(void) {
    setbuf(stdout, NULL);
    int bad = 0;

    for (unsigned n = 1; n <= MSG_MAX_N; n++) {
        msg_t *m = msg_new(n);
        if (!m) { printf("bounds: n=%u alloc failed\n", n); bad = 1; break; }
        if (msg_len(m) != n) { printf("bounds: n=%u len=%u\n", n, msg_len(m)); bad = 1; }
        for (unsigned i = 0; i < n; i++)
            if (msg_set(m, i, (int)i * 3 - 7) != 0) {
                printf("bounds: n=%u set i=%u rejected\n", n, i); bad = 1;
            }
        long expect = 0;
        for (unsigned i = 0; i < n; i++) {
            int v = 0;
            if (msg_get(m, i, &v) != 0 || v != (int)i * 3 - 7) {
                printf("bounds: n=%u get i=%u wrong\n", n, i); bad = 1;
            }
            expect += (int)i * 3 - 7;
        }
        long s = 0;
        if (msg_sum(m, n, &s) != 0 || s != expect) {
            printf("bounds: n=%u sum wrong\n", n); bad = 1;
        }
        /* 越界写必须被拒绝，不能落进内存 */
        if (msg_set(m, n, 1) == 0) { printf("bounds: n=%u set[n] accepted\n", n); bad = 1; }
        msg_free(m);
    }

    /* 区间外：0 和 301+ 不允许分配 */
    if (msg_new(0) != 0) { printf("bounds: n=0 accepted\n"); bad = 1; }
    if (msg_new(MSG_MAX_N + 1) != 0) { printf("bounds: n=301 accepted\n"); bad = 1; }
    if (msg_new(~0u) != 0) { printf("bounds: n=UINT_MAX accepted\n"); bad = 1; }

    printf("flexarr_bounds: %s (n=1..%u)\n", bad ? "FAIL" : "PASS", MSG_MAX_N);
    return bad;
}
