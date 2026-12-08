#include <stdio.h>
#include "ptrarith.h"

int main(void) {
    setbuf(stdout, NULL);
    const char *h = "hello world";
    printf("ptrarith: find 'world'=%ld\n", find_sub(h, 11, "world"));
    printf("ptrarith: find 'zzz'=%ld\n", find_sub(h, 11, "zzz"));
    return 0;
}
