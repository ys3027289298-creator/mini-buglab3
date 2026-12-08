#include "errnoreset.h"
#include "shortio.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

int try_parse(const char *s, long *out) {
    char *end = 0;
    /* 没有先把 errno 置零，上一次的残留会被当成这次的错误 */
    long v = strtol(s, &end, 10);
    if (errno != 0) return 0;
    *out = v;
    return 1;
}

long try_read(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    /* 单次 read 的短读会被当成完整结果；改走 read_all 循环读满或到 EOF。 */
    size_t got = 0;
    long r = read_all(fd, buf, n, &got);
    close(fd);
    return r < 0 ? -1 : (long)got;
}
