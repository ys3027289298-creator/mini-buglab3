/* 基线：旧接口只调一次系统的 write/read 实现，用于耗时对比。 */
#include <errno.h>
#include <unistd.h>
#include "legacy_shortio.h"

long legacy_write_all(int fd, const void *buf, size_t n) {
    return (long)write(fd, buf, n);
}

long legacy_read_all(int fd, void *buf, size_t n) {
    return (long)read(fd, buf, n);
}
