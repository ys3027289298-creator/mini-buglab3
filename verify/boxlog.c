#define _GNU_SOURCE
#include "boxlog.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>

uint64_t boxlog_now_ns(void) {
    struct timespec ts;
    /* RAW 单调时钟：不受 NTP/墙钟回拨影响，适合顺序与间隔核对。 */
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static long boxlog_tid(void) {
#ifdef SYS_gettid
    return (long)syscall(SYS_gettid);
#else
    return (long)getpid();
#endif
}

int boxlog_open(boxlog_t *log, const char *path,
                const char *driver, const char *impl) {
    if (!log || !path) return -1;
    memset(log, 0, sizeof *log);
    log->f = fopen(path, "w");
    if (!log->f) return -1;
    /* 无缓冲：每条事件立即落盘，顺序即写出顺序。 */
    setvbuf(log->f, NULL, _IONBF, 0);
    snprintf(log->driver, sizeof log->driver, "%s", driver ? driver : "?");
    snprintf(log->impl, sizeof log->impl, "%s", impl ? impl : "?");
    log->seq = 0;
    return 0;
}

void boxlog_event(boxlog_t *log, const char *box, const char *phase,
                   const char *op, const char *result,
                   size_t len, uint64_t count) {
    if (!log || !log->f) return;
    uint64_t ts_ns = boxlog_now_ns();
    log->seq++;
    fprintf(log->f,
            "{\"seq\":%llu,\"ts_ns\":%llu,\"pid\":%d,\"tid\":%ld,"
            "\"driver\":\"%s\",\"impl\":\"%s\",\"box\":\"%s\","
            "\"phase\":\"%s\",\"op\":\"%s\",\"result\":\"%s\","
            "\"len\":%zu,\"count\":%llu}\n",
            (unsigned long long)log->seq,
            (unsigned long long)ts_ns,
            (int)getpid(),
            boxlog_tid(),
            log->driver, log->impl,
            box ? box : "?", phase ? phase : "?",
            op ? op : "?", result ? result : "?",
            len, (unsigned long long)count);
}

void boxlog_close(boxlog_t *log) {
    if (!log) return;
    if (log->f) {
        fflush(log->f);
        fclose(log->f);
        log->f = NULL;
    }
}
