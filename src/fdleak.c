#include "fdleak.h"
#include "fdlife.h"

#include <errno.h>
#include <stddef.h>

/* 成功路径与失败路径都由 fdlife 负责关闭，读失败时描述符不会漏。 */
long read_head(const char *path, char *buf, size_t n) {
    fdh_t h = fdlife_open_ro(path, "config");
    if (h == FDH_INVALID) return -1;          /* errno 来自 open */
    long got = fdlife_read(h, buf, n);
    int saved = errno;
    fdlife_close(h);
    errno = saved;
    return got;
}

int read_many(const char **paths, int count, char *buf, size_t n,
              read_many_stats_t *stats) {
    if (!paths && count > 0) return -1;
    if (count < 0) return -1;
    int ok = 0, open_failed = 0, read_failed = 0;
    for (int i = 0; i < count; i++) {
        fdh_t h = fdlife_open_ro(paths[i], "config");
        if (h == FDH_INVALID) {
            open_failed++;
            continue;
        }
        long got = fdlife_read(h, buf, n);
        /* 成功和失败都走同一个关闭入口 */
        int saved = errno;
        fdlife_close(h);
        errno = saved;
        if (got >= 0) ok++;
        else read_failed++;
    }
    if (stats) {
        stats->ok = ok;
        stats->open_failed = open_failed;
        stats->read_failed = read_failed;
    }
    return ok == count ? 0 : 1;
}
