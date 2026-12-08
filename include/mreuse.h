#include <stddef.h>

/* 映射一个文件，返回映射区首地址，失败返回 NULL。 */
void *map_file(const char *path, size_t *len_out);

/* 解除映射 */
void unmap_file(void *p, size_t len);

/* 在映射区里查某个字节第一次出现的位置，找不到返回 -1 */
long find_byte(void *base, size_t len, unsigned char want);
