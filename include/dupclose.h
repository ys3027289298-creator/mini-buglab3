#ifndef DUPCLOSE_H
#define DUPCLOSE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>  /* off_t */

/*
 * 代际保护的描述符表（dupclose）。
 *
 * 背景：裸 int 描述符由内核分配，关闭后号码会被新打开的文件复用。
 * 若同一个号码被关两次，第二次 close 关掉的可能是两次关闭之间别人刚打开、
 * 恰好复用了这个号码的描述符；之后的读写全部落进别人的文件，且没有任何越界报错。
 *
 * 做法：调用方不再持有裸 int，只持有句柄 fdh_t。句柄把“槽位号”和“代际”打包：
 *
 *     fdh_t = (uint64_t)generation << 32 | (uint32_t)slot_index_1based
 *
 * 每个槽位记录当前真实描述符与当前代际；槽位每次回收后再分配时代际加一。
 * 关闭走唯一入口 fdt_close：代际不匹配或槽位已空一律返回 -1/EBADF，
 * 因此同一个句柄关第二次必失败，也绝不会碰到复用同一槽位的新描述符。
 *
 * 表是单线程语义（服务端可在同一把串行锁内调用，见 server/fd_server.py）；
 * 关闭的表内裁决路径是常数次数组访问，不含扫描与系统调用，单次在纳秒级。
 */

/* 句柄；0 是无效句柄（槽位号与代际都从 1 开始，合法句柄不可能为 0）。 */
typedef uint64_t fdh_t;

#define FDH_INVALID ((fdh_t)0u)

/* 验收覆盖的容量档位：描述符数从 8 到 6536，每一档都满足全部正确性条目。 */
#define FDT_CAP_MIN 8u
#define FDT_CAP_MAX 6536u

/* 槽位对调用方不透明。 */
typedef struct fdt_slot fdt_slot;

struct fdt_table {
    fdt_slot *slots;       /* cap 个槽位，fdt_init 时分配 */
    unsigned  *free_stack;  /* 空闲槽位下标栈（LIFO，保证刚回收的槽位优先复用） */
    unsigned   free_top;
    unsigned   cap;         /* 容量，即同时存活句柄数的硬上限 */
    unsigned   live;        /* 当前存活句柄数 */
    unsigned long opens_total;   /* 累计成功登记（打开/接管）次数 */
    unsigned long closes_total;  /* 累计通过校验并回收的关闭次数 */
};

/* 初始化调用方提供的表存储；cap 至少为 1（验收区间 [8,6536]）。成功返回 0。 */
int fdt_init(struct fdt_table *t, unsigned cap);
/* 释放表内资源并关闭仍存活的底层描述符；不释放 t 本身。 */
void fdt_fini(struct fdt_table *t);

/* 堆分配版本，供 C 测试与其他语言（ctypes）使用；失败返回 NULL 并置 errno。 */
struct fdt_table *fdt_create(unsigned cap);
void fdt_destroy(struct fdt_table *t);

unsigned      fdt_capacity(const struct fdt_table *t);
unsigned      fdt_live(const struct fdt_table *t);
unsigned long fdt_opens(const struct fdt_table *t);
unsigned long fdt_closes(const struct fdt_table *t);

/* 打开文件并登记进表；flags/mode 语义同 open(2)，label 是原样携带的归属标记（可 NULL）。
 * 成功返回句柄；失败返回 FDH_INVALID 并设置 errno（打开失败不会留下表项）。 */
fdh_t fdt_open(struct fdt_table *t, const char *path, int flags,
               unsigned mode, const char *label);

/* 登记一个已经拿到的裸描述符（accept/dup/管道等），表接管其生命周期。
 * 成功返回句柄；失败返回 FDH_INVALID 并设置 errno（失败时负责关闭 rawfd）。 */
fdh_t fdt_adopt(struct fdt_table *t, int rawfd, const char *label);

/*
 * 关闭句柄的唯一入口。
 * 成功（第一次有效关闭）返回 0；以下情况返回 -1 且 errno=EBADF：
 *   - 句柄为 FDH_INVALID / 槽位号越界 / 代际为 0；
 *   - 同一个句柄关第二次（槽位已空或代际已变）；
 *   - 关闭一个从未打开过的句柄（代际与槽位对不上）。
 * 底层 close(2) 失败时返回 -1 并透传 errno，但槽位已经回收、旧句柄已经永久失效。
 */
int fdt_close(struct fdt_table *t, fdh_t h);

/* 句柄当前是否有效（槽位占用且代际匹配）。 */
int fdt_valid(const struct fdt_table *t, fdh_t h);

/* 取底层裸描述符；句柄失效返回 -1 并置 EBADF。仅用于必须直接交系统调用的场合。 */
int fdt_raw(struct fdt_table *t, fdh_t h);

/* 经表读写：先做代际校验，再调 read(2)/write(2)，返回值与 errno 语义完全一致。 */
long fdt_read(struct fdt_table *t, fdh_t h, void *buf, size_t n);
long fdt_write(struct fdt_table *t, fdh_t h, const void *buf, size_t n);
/* 定位读写偏移，语义同 lseek(2)；句柄失效返回 -1/EBADF。 */
off_t fdt_seek(struct fdt_table *t, fdh_t h, off_t offset, int whence);
long fdt_pread(struct fdt_table *t, fdh_t h, void *buf, size_t n, off_t offset);
long fdt_pwrite(struct fdt_table *t, fdh_t h, const void *buf, size_t n, off_t offset);

/* 句柄解码，主要给测试与接口层展示。 */
unsigned fdt_slot_index(fdh_t h);  /* 1 基槽位号 */
unsigned fdt_generation(fdh_t h);

/*
 * 关闭路径上的表内裁决核心：校验句柄、作废槽位、压回空闲栈、更新计数，
 * 并把底层裸描述符通过 raw_out 交回调用方释放（本函数不调用 close(2)）。
 * fdt_close 就是它加上一次 close(2)。性能验收量的是这一层（30ns 预算），
 * 因为 close(2) 系统调用本身在本机约 0.7~1.2 微秒，不属于描述符表的开销。
 * 成功返回 0；句柄无效返回 -1/EBADF，且 *raw_out 不被改写。
 */
int fdt_retire(struct fdt_table *t, fdh_t h, int *raw_out);

#endif /* DUPCLOSE_H */
