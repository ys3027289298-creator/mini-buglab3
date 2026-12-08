#include "shortio.h"

#include <errno.h>
#include <unistd.h>

long write_all(int fd, const void *buf, size_t n, size_t *written) {
    const unsigned char *p = buf;
    size_t off = 0;

    while (off < n) {
        ssize_t w = write(fd, p + off, n - off);
        /* 热路径：off < n 一次比较 + off 一个循环变量；错误判断走冷路径。 */
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            /* EAGAIN/EWOULDBLOCK 不空转：非阻塞 fd 此刻写不进去，上报断点。 */
            *written = off;
            if (w == 0) errno = EIO; /* 0 无法推进，继续循环会死锁 */
            return -1;
        }
        off += (size_t)w;
    }
    *written = off;
    return (long)off;
}

long read_all(int fd, void *buf, size_t n, size_t *got) {
    unsigned char *p = buf;
    size_t off = 0;

    while (off < n) {
        ssize_t r = read(fd, p + off, n - off);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            /* r == 0 是提前 EOF：不是错误，返回已读量。 */
            break;
        }
        off += (size_t)r;
    }
    *got = off;
    return (long)off;
}
