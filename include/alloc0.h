#include <stddef.h>
/* 按 n 个元素分配，n 为 0 时返回一个可释放的空块。 */
void *alloc_n(unsigned n, unsigned elem);
/* 释放 */
void free_n(void *p);
