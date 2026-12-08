#include <stdio.h>
#include "macroside.h"

int main(void) {
    setbuf(stdout, NULL);
    int v[6] = {3, 9, 2, 7, 5, 1};
    int c = 0;
    int m = max_with_count(v, 6, &c);
    printf("macroside: max=%d count=%d (expect max 9, count 5)\n", m, c);
    return 0;
}
