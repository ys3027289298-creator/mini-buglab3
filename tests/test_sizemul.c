#include <stdio.h>
#include <string.h>
#include "sizemul.h"

int main(void) {
    setbuf(stdout, NULL);
    /* 65536 * 65536 = 2^32，在 32 位无符号上回绕成 0 */
    unsigned n = 65536, elem = 65536;
    void *p = alloc_array(n, elem);
    printf("sizemul: n=%u elem=%u ptr=%p\n", n, elem, p);
    if (p) {
        /* 按真实大小用，写第一个元素就出去了 */
        memcpy(p, "x", 1);
        void *t = elem_at(p, n - 1, elem);
        printf("sizemul: last=%p\n", t);
        memcpy(t, "y", 1);
    }
    return 0;
}
