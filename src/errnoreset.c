#include "errnoreset.h"
#include "fdlife.h"

#include <errno.h>
#include <stdlib.h>

int try_parse(const char *s, long *out) {
    char *end = 0;
    /* 没有先把 errno 置零，上一次的残留会被当成这次的错误 */
    long v = strtol(s, &end, 10);
    if (errno != 0) return 0;
    *out = v;
    return 1;
}

long try_read(const char *path, char *buf, size_t n) {
    fdh_t h = fdlife_open_ro(path, "try_read");
    if (h == FDH_INVALID) return -1;
    long got = fdlife_read(h, buf, n);
    int saved = errno;
    fdlife_close(h);
    errno = saved;
    return got;
}
