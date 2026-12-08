#include <stdio.h>
#include <string.h>
#include "stackret.h"

int main(void) {
    setbuf(stdout, NULL);
    char *p = make_buf(8);
    printf("stackret: ptr=%p\n", (void *)p);
    /* 先调别的函数，把栈覆盖掉，再读旧指针 */
    char filler[128];
    memset(filler, 'Z', sizeof filler);
    printf("stackret: first byte=%c\n", p[0]);
    printf("stackret: use=%d\n", use_buf(p, 8));
    return 0;
}
