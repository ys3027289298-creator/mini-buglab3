#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "shortio.h"

/* 构造 EINTR：子进程持续排空管道，父进程用 POSIX 定时器每 50us 打一次
 * SIGALRM。write_all 必须内部重试，最终写成完整 n 字节。 */
static volatile long hits;
static void on_alarm(int sig) { (void)sig; hits++; }

int main(void) {
    setbuf(stdout, NULL);
    int pfd[2];
    if (pipe(pfd) != 0) return 1;

    pid_t rd = fork();
    if (rd == 0) {
        unsigned char buf[4096];
        for (;;) {
            ssize_t r = read(pfd[0], buf, sizeof buf);
            if (r <= 0) _exit(0);
        }
    }
    close(pfd[0]);

    signal(SIGALRM, on_alarm);
    timer_t tid;
    struct sigevent sev;
    memset(&sev, 0, sizeof sev);
    sev.sigev_notify = SIGEV_SIGNAL;
    sev.sigev_signo = SIGALRM;
    if (timer_create(CLOCK_MONOTONIC, &sev, &tid) != 0) return 1;
    struct itimerspec every = {{0, 50 * 1000L}, {0, 50 * 1000L}};
    timer_settime(tid, 0, &every, NULL);

    size_t n = 64u << 10;
    unsigned char *b = malloc(n);
    if (!b) return 1;
    for (size_t i = 0; i < n; i++) b[i] = (unsigned char)(i * 13u + 5u);

    size_t got = 0;
    long w = write_all(pfd[1], b, n, &got);

    struct itimerspec stop;
    memset(&stop, 0, sizeof stop);
    timer_settime(tid, 0, &stop, NULL);
    timer_delete(tid);

    close(pfd[1]);
    kill(rd, SIGKILL);
    waitpid(rd, NULL, 0);

    printf("shortio_eintr: requested=%zu ret=%ld written=%zu signal_hits=%ld\n",
           n, w, got, hits);
    int ok = w == (long)n && got == n && hits > 0;
    printf("shortio_eintr: retried through EINTR: %s\n", ok ? "yes" : "NO");
    free(b);
    return ok ? 0 : 1;
}
