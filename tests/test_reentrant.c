#include <stdio.h>
#include <string.h>
#include "reentrant.h"

int main(void) {
    setbuf(stdout, NULL);
    int failures = 0;

    printf("reentrant: itoa=%s\n", itoa_cached(42));
    const char *pair = pair_text(11, 22);
    printf("reentrant: pair=%s (expect 11|22)\n", pair);
    if (strcmp(pair, "11|22") != 0) {
        printf("reentrant: FAIL pair_text(11,22)=%s\n", pair);
        failures++;
    }

    /* 连续两次调用必须返回互不别名、各自正确的缓冲。 */
    const char *p = itoa_cached(1);
    const char *q = itoa_cached(2);
    printf("reentrant: same_ptr=%d p=%s q=%s\n", p == q, p, q);
    if (p == q || strcmp(p, "1") != 0 || strcmp(q, "2") != 0) {
        printf("reentrant: FAIL consecutive itoa calls alias/overwrite\n");
        failures++;
    }

    /* pair_text 内部两次格式化不得互相覆盖。 */
    const char *r = pair_text(-9223372036854775807L - 1, 1234567890L);
    printf("reentrant: extremes=%s\n", r);
    if (strcmp(r, "-9223372036854775808|1234567890") != 0) {
        printf("reentrant: FAIL extremes=%s\n", r);
        failures++;
    }

    /* 多次连续调用后旧指针仍应有效（轮转环容量内）。 */
    const char *held[8];
    char expect[8][24];
    for (int i = 0; i < 8; i++) {
        held[i] = itoa_cached(1000 + i);
        snprintf(expect[i], sizeof expect[i], "%d", 1000 + i);
    }
    for (int i = 0; i < 8; i++) {
        if (strcmp(held[i], expect[i]) != 0) {
            printf("reentrant: FAIL held[%d]=%s expect=%s\n", i, held[i], expect[i]);
            failures++;
        }
    }

    if (failures == 0) {
        printf("reentrant: OK\n");
        return 0;
    }
    printf("reentrant: %d FAILURE(S)\n", failures);
    return 1;
}
