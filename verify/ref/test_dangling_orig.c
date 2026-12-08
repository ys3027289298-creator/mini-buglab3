#include <stdio.h>
#include "dangling.h"

int main(void) {
    setbuf(stdout, NULL);
    strbox_t b;
    box_init(&b);
    box_set(&b, "hello");
    printf("dangling: s='%s'\n", box_get(&b));
    box_free(&b);
    /* 释放之后还读 */
    printf("dangling: after free s='%s'\n", box_get(&b));
    return 0;
}
