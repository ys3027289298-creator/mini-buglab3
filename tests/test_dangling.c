#include <stdio.h>
#include <string.h>
#include "dangling.h"

/* 回归测试：dangling 容器重做后的契约。
 * 1) 未释放时读到的内容必须与写入完全一致；
 * 2) box_free 之后 box_get 必须返回 NULL（读侧判空），
 *    绝不能再读到释放前的字符串。
 * 返回 0 表示通过，非 0 表示契约被破坏。 */
int main(void) {
    setbuf(stdout, NULL);

    const char *marker = "STALE-STRING-BEFORE-RELEASE-0123456789-ABCDEF";
    strbox_t b;
    box_init(&b);

    if (!box_set(&b, "hello")) {
        printf("dangling: FAIL box_set(\"hello\") returned 0\n");
        return 1;
    }
    const char *alive = box_get(&b);
    if (alive == NULL || strcmp(alive, "hello") != 0) {
        printf("dangling: FAIL alive read: %s\n", alive ? alive : "(null)");
        return 1;
    }
    printf("dangling: alive s='%s' n=%zu\n", alive, b.n);

    if (!box_set(&b, marker)) {
        printf("dangling: FAIL box_set(marker) returned 0\n");
        return 1;
    }
    alive = box_get(&b);
    if (alive == NULL || strcmp(alive, marker) != 0 || b.n != strlen(marker)) {
        printf("dangling: FAIL marker content mismatch\n");
        return 1;
    }
    printf("dangling: marker alive s='%s'\n", alive);

    box_free(&b);

    /* 释放之后读：读侧必须判空，拿到 NULL 才算正确。 */
    const char *after = box_get(&b);
    if (after != NULL) {
        printf("dangling: FAIL after free box_get returned non-NULL '%s'\n", after);
        return 1;
    }
    printf("dangling: after free box_get returned NULL (null-checked read)\n");

    /* 再释放一次也必须安全（幂等的置空）。 */
    box_free(&b);
    if (box_get(&b) != NULL) {
        printf("dangling: FAIL double free/read returned non-NULL\n");
        return 1;
    }
    printf("dangling: double free + read still NULL\n");

    printf("dangling: OK\n");
    return 0;
}
