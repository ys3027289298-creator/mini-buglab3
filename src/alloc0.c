/*
 * alloc0.c —— 零字节安全的快速分配器实现。
 *
 * 设计要点见 include/alloc0.h 顶部契约。概括：
 *   - 0 字节：返回单调递增、互不相同的只读保护区指针（mmap PROT_READ），
 *     写操作由内核页权限拦截；释放仅做范围识别与计数，绝不交给 free()。
 *   - 非 0 小尺寸：15 档 2 的幂尺寸类，块从 2MiB 竞技场中按定长步长
 *     切出，块头前置、尾部 16 字节金丝雀。
 *   - 大尺寸（>256KiB）：按页对齐 mmap 精确容纳，释放时 munmap 轮转。
 *   - 八条验收中的“释放后再申请得到不同块”由每类隔离队列保证：
 *     刚释放的块先进入该类深度 QDEPTH 的 FIFO 隔离队列尾部，只有队列
 *     满后最老的块才轮转到空闲栈；因此紧随 free 的同尺寸 alloc 不可能
 *     取回刚释放的那一块（多线程交错下同样有足够隔离深度），块最终仍
 *     会回收复用。
 */
#define _GNU_SOURCE 1
#include "alloc0.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* ---------- 诊断计数 ---------- */

static _Atomic unsigned long long g_alloc_count = 0;
static _Atomic unsigned long long g_free_count = 0;
static _Atomic unsigned long long g_zero_count = 0;
static _Atomic unsigned long long g_overflow_count = 0;
static _Atomic unsigned long long g_seed_ctr = 0;

unsigned long long alloc0_alloc_count(void)  { return atomic_load_explicit(&g_alloc_count, memory_order_relaxed); }
unsigned long long alloc0_free_count(void)  { return atomic_load_explicit(&g_free_count, memory_order_relaxed); }
unsigned long long alloc0_zero_count(void)  { return atomic_load_explicit(&g_zero_count, memory_order_relaxed); }
unsigned long long alloc0_overflow_count(void) { return atomic_load_explicit(&g_overflow_count, memory_order_relaxed); }

/* ---------- 零字节只读保护区 ---------- */

#define ZONE_SLOT      16u                 /* 每个零分配占用的地址步长（16 对齐） */
#define ZONE_SIZE      (1u << 28)          /* 256MiB 虚拟区间 -> 约 1670 万个槽 */

static _Atomic(unsigned char *) g_zone_base = NULL;
static _Atomic size_t g_zone_off = 0;
static pthread_mutex_t g_zone_init_mu = PTHREAD_MUTEX_INITIALIZER;

static unsigned char *zone_ensure(void) {
    unsigned char *z = atomic_load_explicit(&g_zone_base, memory_order_acquire);
    if (z != NULL) return z;

    pthread_mutex_lock(&g_zone_init_mu);
    z = atomic_load_explicit(&g_zone_base, memory_order_acquire);
    if (z == NULL) {
        void *m = mmap(NULL, ZONE_SIZE, PROT_READ,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m != MAP_FAILED) {
            z = (unsigned char *)m;
            atomic_store_explicit(&g_zone_base, z, memory_order_release);
        }
    }
    pthread_mutex_unlock(&g_zone_init_mu);
    return z;  /* mmap 失败时为 NULL，零分配退化为返回 NULL（契约允许） */
}

int alloc0_is_zero_sentinel(const void *p) {
    const unsigned char *z = atomic_load_explicit(&g_zone_base, memory_order_acquire);
    if (z == NULL || p == NULL) return 0;
    uintptr_t a = (uintptr_t)p;
    uintptr_t b = (uintptr_t)z;
    return (a >= b && a < b + ZONE_SIZE) ? 1 : 0;
}

static void *alloc_zero(void) {
    unsigned char *z = zone_ensure();
    if (z == NULL) return NULL;

    size_t off = atomic_fetch_add_explicit(&g_zone_off, ZONE_SLOT,
                                            memory_order_relaxed);
    /* 区间耗尽（正常运行不可能达到）：改用 NULL 策略，仍然安全。 */
    if (off > ZONE_SIZE - ZONE_SLOT) return NULL;

    atomic_fetch_add_explicit(&g_zero_count, 1, memory_order_relaxed);
    return z + off;
}

/* ---------- 普通块：块头 / 金丝雀 / 尺寸类 ---------- */

#define ALLOC0_MAGIC_LIVE  0x41303031u   /* 'A''0''0''1' */
#define ALLOC0_MAGIC_FREE  0x46303031u   /* 'F''0''0''1' */
#define CLS_LARGE          0x7fffffffu
#define REDZONE_BYTES      16u
#define HDR_SIZE           ((size_t)32)  /* 与 Hdr 布局一致，payload 16 对齐 */
#define ARENA_BYTES        (2u << 20)    /* 2MiB 竞技场 */
#define SLAB_MAX_BYTES     (262144u)     /* 256KiB 以上走大对象 mmap 路径 */

typedef struct Hdr {
    uint32_t magic;        /* ALLOC0_MAGIC_LIVE / ALLOC0_MAGIC_FREE */
    uint32_t cls;          /* 尺寸类下标，或 CLS_LARGE */
    size_t   cap;          /* 可用 payload 容量（>= 请求字节数） */
    struct Hdr *next;      /* 空闲栈链接（块处于空闲栈时有效） */
    uint64_t seed;         /* 金丝雀种子 */
} Hdr;

/* 15 档：16,32,...,262144（2^4 .. 2^18） */
static const size_t CLASS_CAP[15] = {
    16, 32, 64, 128, 256, 512, 1024, 2048, 4096,
    8192, 16384, 32768, 65536, 131072, 262144
};
#define NCLS ((int)(sizeof(CLASS_CAP) / sizeof(CLASS_CAP[0])))
#define QDEPTH 32           /* 每尺寸类隔离队列深度：刚释放块延迟复用 */

static size_t g_stride[NCLS];

static int class_for(size_t bytes) {
    if (bytes <= 16) return 0;
    /* 最小的 2 的幂 cap >= bytes：下标 = floor(log2(bytes-1)) + 1 - 4 */
    return (int)(64 - (unsigned)__builtin_clzll((unsigned long long)(bytes - 1))) - 4;
}

static void paint_canary(Hdr *h) {
    unsigned char *rz = (unsigned char *)h + HDR_SIZE + h->cap;
    uint64_t seed = h->seed ^ (uintptr_t)h;
    for (unsigned i = 0; i < REDZONE_BYTES; ++i) {
        rz[i] = (unsigned char)((seed >> ((i & 7u) * 8)) ^ (uint64_t)(0x5A + i));
    }
}

static int canary_ok(const Hdr *h) {
    const unsigned char *rz = (const unsigned char *)h + HDR_SIZE + h->cap;
    uint64_t seed = h->seed ^ (uintptr_t)h;
    for (unsigned i = 0; i < REDZONE_BYTES; ++i) {
        unsigned char expect =
            (unsigned char)((seed >> ((i & 7u) * 8)) ^ (uint64_t)(0x5A + i));
        if (rz[i] != expect) return 0;
    }
    return 1;
}

typedef struct Arena {
    struct Arena *next;
    unsigned char *base;
    size_t size;
    size_t used;
} Arena;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static Arena *g_arena_head;
static Arena *g_arena_cur;
static Hdr *g_free_stack[NCLS];   /* 可立即复用的空闲块（LIFO） */
static Hdr *g_q_head[NCLS];      /* 隔离 FIFO 队首（最老） */
static Hdr *g_q_tail[NCLS];      /* 隔离 FIFO 队尾（最新） */
static int g_q_len[NCLS];
static Hdr *g_large_quarantine;   /* 大对象单格隔离 */

static size_t page_size(void) {
    long p = sysconf(_SC_PAGESIZE);
    return p > 0 ? (size_t)p : 4096;
}

static size_t align_up(size_t v, size_t a) {
    return (v + (a - 1)) & ~(a - 1);
}

/* 大对象映射长度（块头 + payload + 金丝雀，按页向上取整）。
 * 请求过大导致加法/取整溢出时返回 0，调用方按分配失败返回 NULL，
 * 与 malloc 对超大请求的行为一致，避免回绕后的野写。 */
static size_t large_map_len(size_t bytes) {
    size_t ps = page_size();
    if (bytes > SIZE_MAX - HDR_SIZE - REDZONE_BYTES) return 0;
    size_t raw = HDR_SIZE + bytes + REDZONE_BYTES;
    if (raw > SIZE_MAX - (ps - 1)) return 0;
    return align_up(raw, ps);
}

static Arena *arena_new(size_t bytes) {
    void *m = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return NULL;
    Arena *a = (Arena *)calloc(1, sizeof(*a));
    if (a == NULL) { munmap(m, bytes); return NULL; }
    a->base = (unsigned char *)m;
    a->size = bytes;
    a->next = g_arena_head;
    g_arena_head = a;
    return a;
}

/* 调用方持有 g_mu。 */
static Hdr *carve_block(int cls) {
    size_t stride = g_stride[cls];
    Arena *a = g_arena_cur;
    if (a == NULL || a->used + stride > a->size) {
        a = arena_new(ARENA_BYTES);
        if (a == NULL) return NULL;
        g_arena_cur = a;
    }
    Hdr *h = (Hdr *)(a->base + a->used);
    a->used += stride;
    return h;
}

static Hdr *large_alloc_locked(size_t bytes) {
    size_t map_len = large_map_len(bytes);
    if (map_len == 0) return NULL;
    void *m = mmap(NULL, map_len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return NULL;
    Hdr *h = (Hdr *)m;
    h->magic = ALLOC0_MAGIC_LIVE;
    h->cls = CLS_LARGE;
    h->cap = bytes;
    h->next = NULL;
    h->seed = atomic_fetch_add_explicit(&g_seed_ctr, 1, memory_order_relaxed) + 1;
    paint_canary(h);
    return h;
}

static void large_unmap(Hdr *h) {
    size_t map_len = large_map_len(h->cap);
    if (map_len != 0) munmap(h, map_len);
}

static void *alloc_normal(size_t bytes) {
    pthread_mutex_lock(&g_mu);

    Hdr *h;
    if (bytes <= SLAB_MAX_BYTES) {
        int c = class_for(bytes);
        h = g_free_stack[c];
        if (h != NULL) {
            g_free_stack[c] = h->next;          /* 取出复用块 */
        } else {
            h = carve_block(c);                 /* 从竞技场切新块 */
            if (h == NULL) { pthread_mutex_unlock(&g_mu); return NULL; }
            h->cls = (uint32_t)c;
            h->cap = CLASS_CAP[c];
        }
        h->magic = ALLOC0_MAGIC_LIVE;
        h->next = NULL;
        h->seed = atomic_fetch_add_explicit(&g_seed_ctr, 1, memory_order_relaxed) + 1;
        paint_canary(h);
    } else {
        h = large_alloc_locked(bytes);
        if (h == NULL) { pthread_mutex_unlock(&g_mu); return NULL; }
    }

    pthread_mutex_unlock(&g_mu);
    return (unsigned char *)h + HDR_SIZE;
}

/* ---------- 公共 API ---------- */

void *alloc_bytes(size_t bytes) {
    void *p;
    if (bytes == 0) {
        p = alloc_zero();
    } else {
        p = alloc_normal(bytes);
    }
    if (p != NULL) {
        atomic_fetch_add_explicit(&g_alloc_count, 1, memory_order_relaxed);
    }
    return p;
}

void *alloc_n(unsigned n, unsigned elem) {
    /* 两个 32 位值相乘在 64 位 size_t 内不会回绕（最大 < 2^64）。 */
    return alloc_bytes((size_t)n * (size_t)elem);
}

void free_n(void *p) {
    if (p == NULL) return;
    atomic_fetch_add_explicit(&g_free_count, 1, memory_order_relaxed);

    /* 零字节只读保护区：不是 libc 堆块，识别后直接放行。 */
    if (alloc0_is_zero_sentinel(p)) return;

    Hdr *h = (Hdr *)((unsigned char *)p - HDR_SIZE);
    if (h->magic != ALLOC0_MAGIC_LIVE) {
        /* 非本分配器返回的指针，或已释放过：不冒险解引用/释放。 */
        atomic_fetch_add_explicit(&g_overflow_count, 1, memory_order_relaxed);
        return;
    }

    pthread_mutex_lock(&g_mu);

    if (h->cls == CLS_LARGE) {
        if (!canary_ok(h)) {
            atomic_fetch_add_explicit(&g_overflow_count, 1, memory_order_relaxed);
        }
        if (g_large_quarantine != NULL) {
            large_unmap(g_large_quarantine);    /* 上一个隔离的大对象真正归还 */
        }
        h->magic = ALLOC0_MAGIC_FREE;
        g_large_quarantine = h;                 /* 刚释放的块隔离一格 */
    } else {
        int c = (int)h->cls;
        if (c < 0 || c >= NCLS) {
            pthread_mutex_unlock(&g_mu);
            return;
        }
        if (!canary_ok(h)) {
            atomic_fetch_add_explicit(&g_overflow_count, 1, memory_order_relaxed);
        }
        /* 入隔离 FIFO 尾部：本块在 QDEPTH 次后续释放轮转之前不可被分配。 */
        h->magic = ALLOC0_MAGIC_FREE;
        h->next = NULL;
        if (g_q_len[c] == 0) {
            g_q_head[c] = g_q_tail[c] = h;
        } else {
            g_q_tail[c]->next = h;
            g_q_tail[c] = h;
        }
        g_q_len[c]++;

        if (g_q_len[c] > QDEPTH) {
            /* 队列满：最老的隔离块轮转到空闲栈，供后续分配复用。 */
            Hdr *old = g_q_head[c];
            g_q_head[c] = old->next;
            g_q_len[c]--;
            old->next = g_free_stack[c];
            g_free_stack[c] = old;
        }
    }

    pthread_mutex_unlock(&g_mu);
}

size_t alloc0_usable_size(const void *p) {
    if (p == NULL || alloc0_is_zero_sentinel(p)) return 0;
    const Hdr *h = (const Hdr *)((const unsigned char *)p - HDR_SIZE);
    if (h->magic != ALLOC0_MAGIC_LIVE) return 0;
    return h->cap;
}

int alloc0_check_block(const void *p) {
    if (p == NULL || alloc0_is_zero_sentinel(p)) return 0;
    const Hdr *h = (const Hdr *)((const unsigned char *)p - HDR_SIZE);
    if (h->magic != ALLOC0_MAGIC_LIVE) return 1;
    if (canary_ok(h)) return 0;
    atomic_fetch_add_explicit(&g_overflow_count, 1, memory_order_relaxed);
    return 1;
}

/* 尺寸步长表在首次使用前初始化（C11 静态初始化无法用运行期常量）。 */
__attribute__((constructor))
static void alloc0_init_strides(void) {
    for (int c = 0; c < NCLS; ++c) {
        g_stride[c] = align_up(HDR_SIZE + CLASS_CAP[c] + REDZONE_BYTES, 16);
    }
}
