#include <stdio.h>
#include <errno.h>
#include "errnoreset.h"

int main(void) {
    setbuf(stdout, NULL);
    long v = 0;
    /* 先制造一次失败，把 errno 弄脏 */
    errno = ERANGE;
    printf("errnoreset: parse '123' ok=%d v=%ld (expect ok=1)\n", try_parse("123", &v), v);
    printf("errnoreset: parse 'abc' ok=%d\n", try_parse("abc", &v));
    return 0;
}
