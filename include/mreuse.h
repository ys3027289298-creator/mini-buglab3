#ifndef MREUSE_H
#define MREUSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * 映射所有权层。
 *
 * 装载/卸载由加载器单方面负责；请求线程不再拿裸指针，只通过租约取用：
 * 取用 +1、归还 -1，引用归零才真正解除映射。卸载先关闭取用入口，
 * 在途租约继续有效直至归还，新取用一律失败。
 *
 * 地址复用：装载优先落在固定轮换窗口内 代数%K 的位置，相邻两代地址
 * 不同；窗口有界（K*STRIDE，且在 39 位地址预算之内），地址空间只在
 * 窗口内轮转，不只涨不落。
 */

typedef struct map_lease {
    const void *base;   /* 映射区首地址，仅在租约有效期内可用 */
    size_t len;         /* 映射长度 */
    uint64_t gen;       /* 代数（即模块版本号） */
    int site;           /* 取用点编号，-1 表示未标注 */
    void *_slot;        /* 内部句柄，调用方不得触碰 */
} map_lease;

/* 装载新文件并切换为当前映射；旧代关闭入口，引用归零后解除映射。
 * 返回 0 成功；-1 文件/映射失败；-2 槽位未排空（256 代前有租约未还）。 */
int map_reload(const char *path);

/* 取用当前映射：引用 +1。成功返回 true；当前代已关闭返回 false。 */
bool map_take(map_lease *out);
/* 同上，并记录取用点编号（0..15），用于配对核查。 */
bool map_take_at(int site, map_lease *out);

/* 归还租约：引用 -1；归零且已关闭时解除映射。归还后租约作废。 */
void map_release(map_lease *lease);

/* 在租约有效期内查某个字节第一次出现的位置，找不到返回 -1 */
long find_byte(const map_lease *lease, unsigned char want);

/* 当前代数；0 表示尚未装载 */
uint64_t map_current_gen(void);
/* 当前在途租约总数 */
long map_outstanding(void);
/* 每个取用点的累计取用数 / 在途租约数（site 0..15），越界返回 -1 */
uint64_t map_site_takes(int site);
long map_site_inflight(int site);
/* 累计真正卸载次数（全部发生在引用归零时） */
uint64_t map_munmap_calls(void);
/* 轮换窗口未命中、回退内核选址的次数 */
uint64_t map_hint_fallbacks(void);
/* 取用失败累计次数（发生在卸载关闭窗口内） */
uint64_t map_take_failures(void);

/* 映射表快照（JSON），即落库/前端接口的数据源。返回写入长度。 */
size_t map_snapshot_json(char *buf, size_t cap);

/* 进程退出前卸载当前映射 */
void map_shutdown(void);

#endif
