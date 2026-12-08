#include <stddef.h>

/* 往 fd 写满 n 字节，返回实际写入量。 */
long write_all(int fd, const void *buf, size_t n);

/* 从 fd 读满 n 字节，返回实际读到量。 */
long read_all(int fd, void *buf, size_t n);
