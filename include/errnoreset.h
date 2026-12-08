#include <stddef.h>
/* 尝试解析一个整数，成功返回 1。 */
int try_parse(const char *s, long *out);
/* 读一个文件，成功返回字节数。 */
long try_read(const char *path, char *buf, size_t n);
