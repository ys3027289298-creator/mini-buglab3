#include <stddef.h>
/* 把一段二进制缓冲转成可打印字符串，不可打印的用点代替。 */
int to_printable(const unsigned char *in, size_t n, char *out, size_t cap);
