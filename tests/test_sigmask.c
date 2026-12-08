#include <stdio.h>
#include <signal.h>
#include "sigmask.h"

int main(void) {
    setbuf(stdout, NULL);
    printf("sigmask: ok case=%d\n", critical_work(5));
    printf("sigmask: bad case=%d\n", critical_work(-1));
    sigset_t cur;
    sigprocmask(SIG_BLOCK, 0, &cur);
    printf("sigmask: SIGINT blocked after call=%d (expect 0)\n", sigismember(&cur, SIGINT));
    return 0;
}
