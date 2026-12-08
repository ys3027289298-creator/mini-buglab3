#include <stdio.h>
#include "alloc0.h"

int main(void) {
    setbuf(stdout, NULL);
    void *p = alloc_n(0, 16);
    printf("alloc0: alloc(0)=%p\n", p);
    /* 调用方以为非空就是成功，往里面写 */
    if (!p) { printf("alloc0: null\n"); return 0; }
    *(char *)p = 'x';
    printf("alloc0: wrote ok\n");
    free_n(p);
    return 0;
}
