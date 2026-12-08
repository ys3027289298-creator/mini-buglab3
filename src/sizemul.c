#include "sizemul.h"

#include <limits.h>
#include <stdlib.h>

/* 可注入的分配后端，默认走系统 malloc，测试可替换以模拟内存不足 */
static void *(*g_alloc)(size_t) = NULL;

void alloc_array_set_allocator(void *(*fn)(size_t)) {
    g_alloc = fn;
}

void *alloc_array(unsigned n, unsigned elem, alloc_status_t *err) {
    if (n == 0 || elem == 0) {
        if (err) *err = ALLOC_OK;
        return NULL;
    }

    /* 统一方案：乘法仍在 unsigned 32 位上算，算完检查是否回绕。
     * 本函数不做任何 64 位扩宽，全部路径都走同一条检查。 */
    unsigned total = n * elem;
    if (total / n != elem) {
        /* 回绕：申报字节数超出 unsigned 能精确表达的范围，拒绝分配 */
        if (err) *err = ALLOC_OVERFLOW;
        return NULL;
    }

    /* total 已是精确的申报字节数，转 size_t 不会有精度损失，
     * 因此非超限请求拿到的块不少于申报大小 */
    void *(*do_alloc)(size_t) = g_alloc ? g_alloc : malloc;
    void *p = do_alloc((size_t)total);
    if (!p) {
        if (err) *err = ALLOC_NOMEM;
        return NULL;
    }
    if (err) *err = ALLOC_OK;
    return p;
}

void *elem_at(void *base, unsigned i, unsigned elem) {
    return (unsigned char *)base + (size_t)i * elem;
}
