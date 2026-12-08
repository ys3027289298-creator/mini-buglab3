#include <stdio.h>
#include "negindex.h"

int main(void) {
    setbuf(stdout, NULL);
    int v[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    printf("negindex: tail_at(1)=%d (expect 80)\n", tail_at(v, 8, 1));
    printf("negindex: tail_at(8)=%d (expect 10)\n", tail_at(v, 8, 8));
    /* n 为 0，越界 */
    printf("negindex: tail_at(0)=%d\n", tail_at(v, 8, 0));
    return 0;
}
