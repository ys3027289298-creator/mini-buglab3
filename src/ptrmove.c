#include "ptrmove.h"

#include <string.h>

int pm_position(uint64_t start, size_t width, size_t steps, uint64_t *pos) {
    if (pos == NULL || width == 0) {
        return -1;
    }
    uint64_t w = (uint64_t)width;
    uint64_t n = (uint64_t)steps;

    /* 先判乘法溢出，再判加法溢出；任何溢出都返回错误而不是截断偏移。 */
    if (n != 0 && w > UINT64_MAX / n) {
        return -1;
    }
    uint64_t product = w * n;
    if (start > UINT64_MAX - product) {
        return -1;
    }
    *pos = start + product;
    return 0;
}

void *pm_move(void *base, size_t width, size_t steps) {
    /* 关键：步数必须乘以元素宽度，而不是把步数当字节偏移。 */
    uint64_t delta = (uint64_t)steps * (uint64_t)width;
    return (unsigned char *)base + (size_t)delta;
}

int pm_read_elem(const void *base, size_t buf_len, uint64_t start,
                 size_t width, size_t steps, void *out, size_t out_cap) {
    uint64_t pos;
    if (pm_position(start, width, steps, &pos) != 0) {
        return -1;
    }
    if (base == NULL || out == NULL || out_cap < width) {
        return -1;
    }
    /* 硬边界：元素的最后一个字节也必须在缓冲内。 */
    uint64_t len = (uint64_t)buf_len;
    uint64_t w = (uint64_t)width;
    if (pos > len || len - pos < w) {
        return -1;
    }

    const unsigned char *src = (const unsigned char *)base + (size_t)pos;
    memcpy(out, src, width);
    return (int)width;
}
