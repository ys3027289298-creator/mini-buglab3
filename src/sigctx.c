#include "sigctx.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

static volatile sig_atomic_t g_count;

static void on_signal(int sig) {
    (void)sig;
    /* 处理器里调了非异步安全的函数：snprintf 会拿锁、可能分配 */
    char tmp[32];
    snprintf(tmp, sizeof tmp, "sig %d", sig);
    (void)strlen(tmp);
    g_count++;
}

void install_counter(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGUSR1, &sa, 0);
}

int signal_count(void) { return (int)g_count; }

void raise_signal(void) {
    raise(SIGUSR1);
}
