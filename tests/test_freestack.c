#include <stdio.h>
#include "freestack.h"

int main(void) {
    setbuf(stdout, NULL);
    char *a = make_temp(8);
    printf("freestack: small=%p\n", (void *)a);
    drop_temp(a);
    printf("freestack: dropped small\n");
    char *b = make_temp(1024);
    drop_temp(b);
    printf("freestack: dropped big\n");
    return 0;
}
