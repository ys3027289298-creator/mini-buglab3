#ifndef STACKRET_H
#define STACKRET_H

#include <stddef.h>

/*
 * 生命周期与所有权约定（重做后）：
 *   make_buf 不再返回任何函数内部存储的地址。调用方负责提供缓冲
 *   out（栈数组、堆块均可）及其容量 cap，并始终保有 out 的所有权：
 *     - 缓冲的存储期由调用方决定，make_buf 返回后 out 依然有效可读；
 *     - make_buf 不做任何 malloc/calloc/realloc，因此不存在需要被调
 *       方释放的内存，分配与释放在调用方处自行配对；
 *     - 返回值就是 out 本身，仅为便于链式使用，不引入新的存储期。
 *
 * 契约：
 *   out 必须可写且 cap >= 1；n 为期望填充字节数，n < 0 视同 0。
 *   实际写入 min(n, cap-1) 个内容字节，并始终在末尾补 '\0'，
 *   返回写入的内容字节数（不含结尾的 '\0'），0 <= 返回值 < cap。
 *
 * use_buf 不持有 b，调用期间只读，返回后不保留任何引用。
 */
size_t make_buf(char *out, size_t cap, int n);

/* 用缓冲拼一行；b 为 NULL 时返回 0，否则返回 n。 */
int use_buf(const char *b, int n);

#endif
