#include "strncpy2.h"

#include <string.h>

int rec2_set(rec2_t *r, const char *name, int id) {
    /* 先把整段清零（去掉上一次复用的残留），再拷最多 11 字节，
     * 字段始终带结尾符，读取侧统一按结尾符读。 */
    size_t n = strnlen(name, sizeof r->name - 1);
    memset(r->name, 0, sizeof r->name);
    memcpy(r->name, name, n);
    r->id = id;
    return 1;
}

const char *rec2_name(const rec2_t *r) {
    /* 唯一读法：按结尾符读。字段由 rec2_set 保证带结尾符。 */
    return r->name;
}
