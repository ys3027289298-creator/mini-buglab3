#include <stddef.h>

/* 仅供 bench 对比旧接口的开销，不参与库链接。 */
long legacy_write_all(int fd, const void *buf, size_t n);
long legacy_read_all(int fd, void *buf, size_t n);
