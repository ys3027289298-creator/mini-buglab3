#ifndef FDLIFE_H
#define FDLIFE_H

#include <stddef.h>

/*
 * 统一描述符生命周期。
 *
 * 所有描述符的打开都经过 fdlife_open / fdlife_dup，关闭只由 fdlife_close 负责；
 * 打开失败、读取失败、写失败、mmap 失败等失败路径同样走这一个关闭入口。
 * 调用方不再直接持有 int 描述符，只持有 fdh_t 句柄。
 *
 * 句柄故意保持很轻：一个序号。真实描述符与属主信息放在进程内固定大小的池里，
 * 池的上限是硬上限，句柄本身不随版本增长，也不携带任何额外资源所有权。
 * 因此池大小就是进程常驻描述符的上界，不随请求次数增长。
 */

typedef unsigned int fdh_t;

#define FDH_INVALID ((fdh_t)0u)

/* 池容量。进程常驻描述符的硬上限，超过后打开返回 FDH_INVALID。 */
#define FDLIFE_CAP 192

/* 初始化 / 拆除生命周期。fdlife_init 可重复调用，未关闭的句柄会被强制回收。 */
void fdlife_init(void);
void fdlife_shutdown(void);

/* 当前同时存活的句柄数（含外部挂接的进程描述符）。 */
unsigned fdlife_live(void);

/* 池容量与启动以来打开失败的累计次数，供运维曲线使用。 */
unsigned fdlife_capacity(void);
unsigned long fdlife_open_failures(void);

/*
 * 打开并读/写。path 为空返回 FDH_INVALID，owner 原样携带，用于归属追踪。
 * 失败路径统一由本模块关闭，不会留下描述符。
 */
fdh_t fdlife_open_ro(const char *path, const char *owner);
fdh_t fdlife_open_rw(const char *path, const char *owner);

/* 带显式 mode 的打开；mode 只在 flags 含 O_CREAT 时生效，语义同 open。 */
fdh_t fdlife_open_mk(const char *path, int flags, unsigned mode, const char *owner);

/* 关闭句柄。返回 0 成功；句柄无效返回 -1；底层 close 失败返回 -1 且已回收槽位。 */
int fdlife_close(fdh_t h);

/* 读取。语义与原生 read 完全一致，包括返回值和 errno。 */
long fdlife_read(fdh_t h, void *buf, size_t n);

/* 底层描述符，仅在必须交给系统调用时使用；句柄失效返回 -1。 */
int fdlife_raw(fdh_t h);

/* 句柄是否仍存活。 */
int fdlife_valid(fdh_t h);

#endif
