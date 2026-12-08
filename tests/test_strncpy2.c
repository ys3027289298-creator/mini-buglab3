#include <stdio.h>
#include <string.h>
#include "strncpy2.h"

int main(void) {
    setbuf(stdout, NULL);
    rec2_t r;
    memset(&r, 0x5a, sizeof r);   /* 先填脏值 */
    rec2_set(&r, "abcdefghijklmnop", 7);
    printf("strncpy2: name len=%zu\n", strlen(rec2_name(&r)));
    printf("strncpy2: name='%s'\n", rec2_name(&r));
    return 0;
}
