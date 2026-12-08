#include <stddef.h>
/* 分配结果状态码：溢出与真正的内存不足必须区分开 */
typedef enum {
    ALLOC_OK = 0,        /* 成功，或 n/elem 为 0（返回 NULL） */
    ALLOC_OVERFLOW = 1,  /* n*elem 超出 unsigned 范围，未尝试分配 */
    ALLOC_NOMEM = 2      /* 乘法未溢出，但底层分配失败 */
} alloc_status_t;

/* 按元素个数和元素大小分配一块内存。
 * 统一采用回绕检查：乘法在 unsigned 上计算，先判断是否回绕，
 * 不做 64 位扩宽。溢出时返回 NULL 且 *err = ALLOC_OVERFLOW，
 * 内存不足时返回 NULL 且 *err = ALLOC_NOMEM，二者可区分。
 * err 可为 NULL。n 或 elem 为 0 时返回 NULL 且 *err = ALLOC_OK。 */
void *alloc_array(unsigned n, unsigned elem, alloc_status_t *err);
/* 取第 i 个元素 */
void *elem_at(void *base, unsigned i, unsigned elem);

/* 注入分配后端（供测试区分 OOM 使用）；传 NULL 恢复为系统 malloc。 */
void alloc_array_set_allocator(void *(*fn)(size_t));
