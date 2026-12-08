#include "bufstr.h"

int to_printable(const unsigned char *in, size_t n, char *out, size_t cap) {
    /* 每个输入字节对应一个输出字节，但结尾符没算进去 */
    if (n > cap) n = cap;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = in[i];
        out[i] = (c >= 32 && c < 127) ? (char)c : '.';
    }
    out[n] = '\0';   /* cap 正好等于 n 时写出去 */
    return (int)n;
}
