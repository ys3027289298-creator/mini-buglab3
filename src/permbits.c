#include "permbits.h"

#include <fcntl.h>
#include <unistd.h>

int make_private(const char *path) {
    /* 八进制字面量写成十进制，0600 变成 1100，多出了意外位 */
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 1100);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

int make_public(const char *path) {
    /* 0644 写成 644，八进制与十进制混用 */
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 644);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}
