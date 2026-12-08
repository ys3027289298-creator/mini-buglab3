#include "permbits.h"
#include "fdlife.h"

#include <fcntl.h>

int make_private(const char *path) {
    /* 八进制字面量写成十进制，0600 变成 1100，多出了意外位 */
    fdh_t h = fdlife_open_mk(path, O_CREAT | O_WRONLY | O_TRUNC, 1100, "permbits");
    if (h == FDH_INVALID) return 0;
    fdlife_close(h);
    return 1;
}

int make_public(const char *path) {
    /* 0644 写成 644，八进制与十进制混用 */
    fdh_t h = fdlife_open_mk(path, O_CREAT | O_WRONLY | O_TRUNC, 644, "permbits");
    if (h == FDH_INVALID) return 0;
    fdlife_close(h);
    return 1;
}
