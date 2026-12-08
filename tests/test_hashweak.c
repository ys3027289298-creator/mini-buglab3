#include <stdio.h>
#include "hashweak.h"

int main(void) {
    setbuf(stdout, NULL);
    /* 键的前两个字符都相同 */
    const char *keys[16];
    static char store[16][16];
    for (int i = 0; i < 16; i++) {
        snprintf(store[i], sizeof store[i], "ab_%d", i);
        keys[i] = store[i];
    }
    printf("hashweak: max_bucket=%u (16 keys, 16 buckets, expect ~1)\n", max_bucket(keys, 16, 16));
    return 0;
}
