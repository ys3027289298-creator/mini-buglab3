#ifndef SHORTIO_H
#define SHORTIO_H

#include <stddef.h>

/*
 * 已选方案：接口自己循环。
 *   好处：调用方不用重试，不必关心短写/短读。
 *   代价：失败时“写到哪了”只能另给一个出参，所以 written/got 是必填参数。
 *
 * write_all 语义：
 *   返回 n   —— n 字节全部写出，written == n。
 *   返回 -1  —— 中途停下；errno 保留原因；written 是实际写出的字节数。
 *   “部分写入”既不是成功也不是失败：函数内部继续写，只有真的停下
 *   （错误 / 非阻塞写满）才返回 -1。EINTR 自动重试；EAGAIN、EWOULDBLOCK
 *   不空转；write 返回 0 视为 EIO（否则循环不推进）。
 *   任何一次报成功都不许少写：返回 n 后调用方可立即读回逐字节比对。
 *
 * read_all 语义：
 *   返回 0..n —— 实际读到的字节数；n 表示读满，小于 n 表示提前 EOF（不是错误）。
 *   返回 -1   —— 出错；got 是已读到的字节数。
 *
 * 单次写满的常见路径只多一次比较和一次循环变量自增。
 */
long write_all(int fd, const void *buf, size_t n, size_t *written);

long read_all(int fd, void *buf, size_t n, size_t *got);

#endif
