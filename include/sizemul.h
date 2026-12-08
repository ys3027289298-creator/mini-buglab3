#include <stddef.h>
/* 按元素个数和元素大小分配一块内存。 */
void *alloc_array(unsigned n, unsigned elem);
/* 取第 i 个元素 */
void *elem_at(void *base, unsigned i, unsigned elem);
