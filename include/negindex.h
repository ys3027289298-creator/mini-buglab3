#include <stddef.h>
/*
 * 从尾部取第 n 个元素（n 从 1 开始）：n=1 取最后一个，n=len 取第一个。
 *
 * 入口统一归一化，调用方传入的任何 int 都不会造成越界读：
 *   - n < 1（含 0 和所有负数）按 1 处理；
 *   - n > len 按 len 处理；
 *   - len 为 0 时无可取元素，返回 0 且不解引用 v。
 * 签名保持不变，既有调用方无需修改（语义仍为从 1 开始）。
 */
int tail_at(const int *v, size_t len, int n);
