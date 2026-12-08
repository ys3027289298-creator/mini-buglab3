#include "shortio.h"

#include <unistd.h>

long write_all(int fd, const void *buf, size_t n) {
    /* 只调一次 write，短写时剩下的字节丢了 */
    return (long)write(fd, buf, n);
}

long read_all(int fd, void *buf, size_t n) {
    /* 只调一次 read，短读时剩下的没读到 */
    return (long)read(fd, buf, n);
}
