#include "fdleak.h"
#include "shortio.h"

#include <fcntl.h>
#include <unistd.h>

long read_head(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    /* 单次 read 的短读不可见；改走 read_all，读满或到 EOF 才返回。 */
    size_t got = 0;
    long r = read_all(fd, buf, n, &got);
    /* 只在成功路径上关；读失败时 fd 泄漏 */
    if (r < 0) return -1;
    close(fd);
    return (long)got;
}

int read_many(const char **paths, int count, char *buf, size_t n) {
    int ok = 0;
    for (int i = 0; i < count; i++) {
        if (read_head(paths[i], buf, n) >= 0) ok++;
        /* 每次循环都重新打开，前一次的 fd 如果泄漏就累积 */
    }
    return ok;
}
