#include <stddef.h>

/* 打开一个文件，读前 n 字节到缓冲，返回读到的字节数，失败返回 -1。 */
long read_head(const char *path, char *buf, size_t n);

/* 批量读若干文件，返回成功的个数。 */
int read_many(const char **paths, int count, char *buf, size_t n);
