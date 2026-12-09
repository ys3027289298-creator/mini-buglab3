#include "pathjoin.h"

#include <string.h>

int join_path(char *out, size_t cap, const char *dir, const char *name) {
    if (out == NULL || dir == NULL || name == NULL) return 0;

    size_t dlen = strlen(dir);
    /* 目录结尾的斜杠全部收掉，由中间这一个代替 */
    while (dlen > 0 && dir[dlen - 1] == '/') dlen--;

    /* 文件名开头的斜杠全部收掉，同样由中间这一个代替 */
    size_t skip = 0;
    while (name[skip] == '/') skip++;
    const char *base = name + skip;
    size_t nlen = strlen(base);

    /* 结果固定是 目录主体 + 一个斜杠 + 文件名主体 + 结尾符。
     * 用减法判断容量，避免加法溢出。 */
    if (cap < 2 || dlen > cap - 2 || nlen > cap - 2 - dlen) return 0;

    memcpy(out, dir, dlen);
    out[dlen] = '/';
    memcpy(out + dlen + 1, base, nlen);
    out[dlen + 1 + nlen] = '\0';
    return 1;
}
