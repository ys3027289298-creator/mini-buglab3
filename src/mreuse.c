#define _GNU_SOURCE
#include "mreuse.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* 映射表容量。槽位只有在引用归零且已关闭后才会被新一代复用。 */
#define MAP_SLOTS 256
#define MAP_MAX_SITES 16

/* 地址轮换窗口：装载优先落在窗口内 代数%K 的位置，相邻两代地址不同；
 * 窗口有界（K*STRIDE = 4GB，位于 39 位即 512GB 预算之内），地址空间
 * 只在窗口内轮转，不只涨不落。 */
#define ARENA_K 256
#define ARENA_STRIDE (16ULL * 1024 * 1024)
#define ARENA_BASE 0x3000000000ULL

/* TSan 对地址空间布局有自己的要求，固定提示会触发 fatal；
 * TSan 构建下关闭轮换提示，地址由内核分配（正确性不受影响）。 */
#if defined(__SANITIZE_THREAD__)
#define ARENA_HINT_ENABLED 0
#else
#define ARENA_HINT_ENABLED 1
#endif

#define CLOSED_BIT (1ULL << 63)
#define COUNT_MASK (~CLOSED_BIT)

typedef struct map_slot {
    _Atomic uint64_t state;   /* CLOSED_BIT | 引用计数 */
    uint64_t gen;
    void *base;
    size_t len;
    char path[256];
    char _pad[64];            /* 隔开相邻槽位的缓存行 */
} map_slot;

static map_slot g_slots[MAP_SLOTS];
static _Atomic uint64_t g_current;     /* 当前槽位下标 */
static _Atomic uint64_t g_gen;         /* 已装载代数（即模块版本号） */

static _Atomic long g_outstanding;
static _Atomic uint64_t g_take_ok;
static _Atomic uint64_t g_take_fail;
static _Atomic uint64_t g_munmap_calls;
static _Atomic uint64_t g_hint_fallbacks;
static _Atomic long g_site_inflight[MAP_MAX_SITES];
static _Atomic uint64_t g_site_take[MAP_MAX_SITES];

__attribute__((constructor))
static void map_init(void) {
    for (int i = 0; i < MAP_SLOTS; i++)
        atomic_store_explicit(&g_slots[i].state, CLOSED_BIT, memory_order_relaxed);
}

static void *map_at(uint64_t gen, int fd, size_t len) {
#if ARENA_HINT_ENABLED
    void *hint = (void *)(ARENA_BASE + (gen % ARENA_K) * ARENA_STRIDE);
    void *p = mmap(hint, len, PROT_READ, MAP_PRIVATE | MAP_FIXED_NOREPLACE, fd, 0);
    if (p != MAP_FAILED) return p;
    atomic_fetch_add_explicit(&g_hint_fallbacks, 1, memory_order_relaxed);
#else
    (void)gen;
#endif
    void *q = mmap(0, len, PROT_READ, MAP_PRIVATE, fd, 0);
    return q == MAP_FAILED ? 0 : q;
}

/* 关闭入口并交出加载者引用；归零时真正卸载。 */
static void unload_slot(uint64_t idx) {
    map_slot *s = &g_slots[idx];
    uint64_t prev = atomic_fetch_or_explicit(&s->state, CLOSED_BIT, memory_order_acq_rel);
    if (prev & CLOSED_BIT) return;            /* 空槽，无需卸载 */
    void *base = s->base;  /* 引用尚含加载者一份，槽位不会被复用，先取走地址 */
    size_t len = s->len;
    prev = atomic_fetch_sub_explicit(&s->state, 1, memory_order_acq_rel);
    if ((prev & COUNT_MASK) == 1) {           /* 归零：真正卸载 */
        atomic_fetch_add_explicit(&g_munmap_calls, 1, memory_order_relaxed);
        munmap(base, len);
    }
}

int map_reload(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) { close(fd); return -1; }
    size_t len = (size_t)st.st_size;

    uint64_t gen = atomic_load_explicit(&g_gen, memory_order_acquire) + 1;
    void *p = map_at(gen, fd, len);
    close(fd);
    if (!p) return -1;

    uint64_t idx = gen % MAP_SLOTS;
    map_slot *s = &g_slots[idx];
    uint64_t st0 = atomic_load_explicit(&s->state, memory_order_acquire);
    if ((st0 & COUNT_MASK) != 0 || !(st0 & CLOSED_BIT)) {
        /* 256 代之前的租约还没还：宁可装载失败，不覆盖在用槽位 */
        munmap(p, len);
        return -2;
    }
    s->gen = gen;
    s->base = p;
    s->len = len;
    snprintf(s->path, sizeof s->path, "%s", path);
    atomic_store_explicit(&s->state, 1, memory_order_release);  /* 加载者引用 */

    uint64_t old = atomic_exchange_explicit(&g_current, idx, memory_order_acq_rel);
    atomic_store_explicit(&g_gen, gen, memory_order_release);
    unload_slot(old);
    return 0;
}

bool map_take_at(int site, map_lease *out) {
    for (int attempt = 0; attempt < 8; attempt++) {
        uint64_t idx = atomic_load_explicit(&g_current, memory_order_acquire);
        map_slot *s = &g_slots[idx];
        uint64_t st = atomic_load_explicit(&s->state, memory_order_relaxed);
        for (;;) {
            if (st & CLOSED_BIT) break;
            if (atomic_compare_exchange_weak_explicit(&s->state, &st, st + 1,
                    memory_order_acquire, memory_order_relaxed)) {
                out->base = s->base;
                out->len = s->len;
                out->gen = s->gen;
                out->site = site;
                out->_slot = s;
                atomic_fetch_add_explicit(&g_outstanding, 1, memory_order_relaxed);
                atomic_fetch_add_explicit(&g_take_ok, 1, memory_order_relaxed);
                if (site >= 0 && site < MAP_MAX_SITES) {
                    atomic_fetch_add_explicit(&g_site_inflight[site], 1, memory_order_relaxed);
                    atomic_fetch_add_explicit(&g_site_take[site], 1, memory_order_relaxed);
                }
                return true;
            }
        }
        atomic_fetch_add_explicit(&g_take_fail, 1, memory_order_relaxed);
        /* 当前代正在关闭，重读 g_current 拿新一代 */
    }
    return false;
}

bool map_take(map_lease *out) {
    return map_take_at(-1, out);
}

void map_release(map_lease *lease) {
    if (!lease || !lease->_slot) return;
    map_slot *s = lease->_slot;
    if (lease->site >= 0 && lease->site < MAP_MAX_SITES)
        atomic_fetch_sub_explicit(&g_site_inflight[lease->site], 1, memory_order_relaxed);
    atomic_fetch_sub_explicit(&g_outstanding, 1, memory_order_relaxed);
    lease->_slot = 0;   /* 租约作废，重复归还变为空操作 */
    lease->base = 0;
    void *base = s->base;  /* 本租约仍占一份引用，槽位不会被复用，先取走地址 */
    size_t len = s->len;
    uint64_t prev = atomic_fetch_sub_explicit(&s->state, 1, memory_order_acq_rel);
    if ((prev & COUNT_MASK) == 1) {           /* 归零：真正卸载 */
        atomic_fetch_add_explicit(&g_munmap_calls, 1, memory_order_relaxed);
        munmap(base, len);
    }
}

long find_byte(const map_lease *lease, unsigned char want) {
    const unsigned char *b = lease->base;
    for (size_t i = 0; i < lease->len; i++) if (b[i] == want) return (long)i;
    return -1;
}

uint64_t map_current_gen(void) {
    return atomic_load_explicit(&g_gen, memory_order_acquire);
}

long map_outstanding(void) {
    return atomic_load_explicit(&g_outstanding, memory_order_acquire);
}

uint64_t map_site_takes(int site) {
    if (site < 0 || site >= MAP_MAX_SITES) return (uint64_t)-1;
    return atomic_load_explicit(&g_site_take[site], memory_order_acquire);
}

long map_site_inflight(int site) {
    if (site < 0 || site >= MAP_MAX_SITES) return -1;
    return atomic_load_explicit(&g_site_inflight[site], memory_order_acquire);
}

uint64_t map_munmap_calls(void) {
    return atomic_load_explicit(&g_munmap_calls, memory_order_acquire);
}

uint64_t map_hint_fallbacks(void) {
    return atomic_load_explicit(&g_hint_fallbacks, memory_order_acquire);
}

uint64_t map_take_failures(void) {
    return atomic_load_explicit(&g_take_fail, memory_order_acquire);
}

/* 快照给落库/前端用，调用时要求装载侧静止（无并发 reload），否则字段可能撕裂。 */
size_t map_snapshot_json(char *buf, size_t cap) {
    size_t n = 0;
    n += snprintf(buf + n, cap - n,
        "{\"current_gen\":%llu,\"outstanding\":%ld,\"munmap_calls\":%llu,"
        "\"hint_fallbacks\":%llu,\"sites\":[",
        (unsigned long long)map_current_gen(), map_outstanding(),
        (unsigned long long)map_munmap_calls(),
        (unsigned long long)map_hint_fallbacks());
    for (int i = 0; i < MAP_MAX_SITES; i++) {
        if (n >= cap) return n;
        n += snprintf(buf + n, cap - n, "%s{\"site\":%d,\"takes\":%llu,\"inflight\":%ld}",
            i ? "," : "", i,
            (unsigned long long)map_site_takes(i), map_site_inflight(i));
    }
    n += snprintf(buf + n, cap - n, "],\"slots\":[");
    int used = 0;
    for (int i = 0; i < MAP_SLOTS; i++) {
        if (n >= cap) return n;
        map_slot *s = &g_slots[i];
        if (s->gen == 0) continue;
        uint64_t st = atomic_load_explicit(&s->state, memory_order_acquire);
        const char *st_s = (st & CLOSED_BIT)
            ? ((st & COUNT_MASK) ? "draining" : "drained") : "live";
        n += snprintf(buf + n, cap - n,
            "%s{\"slot\":%d,\"gen\":%llu,\"state\":\"%s\",\"refcount\":%llu,"
            "\"base\":\"%p\",\"len\":%zu,\"path\":\"%s\"}",
            used++ ? "," : "", i, (unsigned long long)s->gen, st_s,
            (unsigned long long)(st & COUNT_MASK), s->base, s->len, s->path);
    }
    n += snprintf(buf + n, cap - n, "]}");
    return n;
}

void map_shutdown(void) {
    uint64_t idx = atomic_load_explicit(&g_current, memory_order_acquire);
    unload_slot(idx);
}
