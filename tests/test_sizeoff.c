#include <stdio.h>
#include "sizeoff.h"

int main(void) {
    setbuf(stdout, NULL);
    int a[16];
    for (int i = 0; i < 16; i++) a[i] = i + 1;
    clear_arr(a, 16);
    int left = 0;
    for (int i = 0; i < 16; i++) if (a[i] != 0) left++;
    printf("sizeoff: left=%d (expect 0)\n", left);
    printf("sizeoff: count=%zu (expect 16)\n", arr_count(a));
    return 0;
}
