#include <stddef.h>
/* 生成一个临时缓冲，返回其地址。 */
char *make_buf(int n);
/* 用返回的缓冲拼一行 */
int use_buf(char *b, int n);
