#include "sigmask.h"

#include <signal.h>

int critical_work(int n) {
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigprocmask(SIG_BLOCK, &set, &old);
    if (n < 0) {
        /* 负数的路径直接返回，屏蔽没有恢复 */
        return -1;
    }
    sigprocmask(SIG_SETMASK, &old, 0);
    return n * 2;
}
