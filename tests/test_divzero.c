#include <stdio.h>
#include "divzero.h"

int main(void) {
    setbuf(stdout, NULL);
    printf("divzero: per_share(100,4)=%ld\n", per_share(100, 4));
    printf("divzero: percent(0,50)=%d\n", percent(0, 50));
    printf("divzero: per_share(100,0)=%ld\n", per_share(100, 0));
    return 0;
}
