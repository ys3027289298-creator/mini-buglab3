#ifndef PTRMOVE_H
#define PTRMOVE_H

#include <stddef.h>
#include <stdint.h>

/*
 * ptrmove —— 指针按“步数”移动的偏移计算（服务端读路径的唯一实现）。
 *
 * 契约（与 C 语言指针算术语义一致）：
 *
 *     走到的字节位置 = 起点 + 步数 × 元素宽度
 *
 * 例：宽度 4（int）移动 3 步 -> 前进 12 字节；
 *     宽度 1（char）移动 3 步 -> 前进  3 字节。
 *
 * 常见缺陷是把“步数”直接当字节数（漏掉乘元素宽度），或重复乘宽度：
 * 移 0 步时公式两边都为起点所以正确，移 1 步以上开始偏，步数越大偏得越多，
 * 读出的是相邻元素的内容；错误偏移通常仍落在缓冲内部，所以没有越界报错。
 *
 * 本模块所有入口都使用同一公式；服务端经 ctypes 调用 pm_position /
 * pm_read_elem，验收测试与纳秒基准也直接链接本文件。
 */

/* 安全计算字节位置 start + steps * width。
 * 成功返回 0 并把位置写入 *pos；width 为 0、指针为空或乘法/加法溢出时
 * 返回 -1（不产生截断的错误偏移）。 */
int pm_position(uint64_t start, size_t width, size_t steps, uint64_t *pos);

/* 热路径内联形态：调用方保证 width > 0 且 start + steps*width 不溢出时，
 * 单次移动就是“一条乘法 + 一条加法”，供纳秒闸门直接测量。 */
static inline uint64_t pm_offset_fast(uint64_t start, size_t width,
                                     size_t steps) {
    return start + (uint64_t)steps * (uint64_t)width;
}

/* 把基址 base 向后移动 steps 个宽度为 width 的元素，返回目标字节指针。
 * 等价于 C 类型化指针的 `(T *)base + steps`（T 的宽度为 width）。
 * 前置条件：width > 0，且结果按 C 规则落在同一数组对象内。 */
void *pm_move(void *base, size_t width, size_t steps);

/* 从 base 指向的、容量为 buf_len 字节的缓冲中，读取相对字节起点 start、
 * 第 steps 个宽度为 width 的元素，共 width 字节到 out（out 容量至少
 * out_cap）。目标区间 [start + steps*width, +width) 必须完全在
 * [0, buf_len) 内；任何参数非法或区间越界都返回 -1，绝不越界读。
 * 成功返回读取字节数（== width）。 */
int pm_read_elem(const void *base, size_t buf_len, uint64_t start,
                 size_t width, size_t steps, void *out, size_t out_cap);

#endif /* PTRMOVE_H */
