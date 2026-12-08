#include "ptrarith.h"

#include <string.h>

long find_sub(const char *hay, size_t n, const char *needle) {
    size_t m = strlen(needle);
    if (m == 0) return -1;
    /* 上界写成 i < n，末尾几次比较会越过 hay 的末尾 */
    for (size_t i = 0; i < n; i++) {
        if (!memcmp(hay + i, needle, m)) return (long)i;
    }
    return -1;
}
