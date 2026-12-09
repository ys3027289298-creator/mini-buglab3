#include "hashweak.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---------- 基础哈希：FNV-1a，覆盖键的全部字节 ----------
 *
 * 旧实现只取前两个字符，同前缀的键必然撞桶；这里遍历整个键，
 * 并且哈希只决定探测起点——桶内仍靠完整键比较定身份。
 */

uint32_t htable_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    /* 0 和 UINT32_MAX 保留给空槽/墓碑标记，做一次无碰撞的挪让 */
    if (h == 0 || h == UINT32_MAX) h = 1;
    return h;
}

unsigned hash_key(const char *s, unsigned buckets) {
    if (buckets == 0) return 0;
    return htable_hash(s) % buckets;
}

unsigned max_bucket(const char **keys, int n, unsigned buckets) {
    if (buckets == 0 || n <= 0) return 0;
    unsigned *cnt = calloc(buckets, sizeof *cnt);
    if (!cnt) return 0;
    for (int i = 0; i < n; i++) cnt[hash_key(keys[i], buckets)]++;
    unsigned m = 0;
    for (unsigned i = 0; i < buckets; i++)
        if (cnt[i] > m) m = cnt[i];
    free(cnt);
    return m;
}

/* ---------- 开放寻址哈希表（线性探测 + 墓碑） ----------
 *
 * 槽位状态由 hash 字段区分：
 *   0            空槽 EMPTY（探测到此即可终止）
 *   UINT32_MAX   墓碑 TOMBSTONE（删除留下，探测时跨过）
 *   其它         使用中
 *
 * 命中同哈希槽之后必须做完整键比较，所以哈希相同但键不同的
 * 两条记录永远不会互相串值。
 *
 * 热路径优化：键、值各不超过 7 字节时直接内联在 24 字节槽内，
 * 一次命中只需槽数组的连续访存，没有任何二级指针追踪；
 * 长键进外部键表、长值进定长块 arena，均不影响短数据路径。
 */
#define TOMBSTONE UINT32_MAX
#define LOAD_NUM 7
#define LOAD_DEN 10

#define INLINE_CAP 7 /* 内联键/值的最大长度（NUL 占第 8 字节） */

/* key_ref：最高位置 1 表示键内联；否则低 31 位是外部键表下标 */
#define KEY_INLINE 0x80000000u
#define KEY_EXT_IDX(r) ((r) & 0x7fffffffu)
#define EXT_MAX 0x7fffffffu

/* val_loc：最高位置 1 表示值内联；否则低 31 位是 arena (块<<16|偏移) */
#define VAL_INLINE 0x80000000u
#define VAL_ARENA_LOC(r) ((r) & 0x7fffffffu)

#define ARENA_BLOCK (64u * 1024u)        /* 块内偏移用 16 位 */
#define ARENA_MAX_BLOCKS (1u << 15)      /* 块号 15 位，定位码 < 2^31 */

typedef struct {
    uint32_t hash;
    uint32_t val_loc;
    uint32_t key_ref;
    char key[INLINE_CAP + 1];
    char val[INLINE_CAP + 1];
} Slot;

typedef struct {
    char *key;
    size_t len;
} ExtKey;

struct htable {
    Slot *slots;
    uint32_t cap;  /* 槽位数，恒为 2 的幂 */
    uint32_t used; /* 使用中 + 墓碑，决定扩容时机 */
    uint32_t live; /* 使用中的条目数 */

    ExtKey *ext_keys;
    uint32_t ext_n;
    uint32_t ext_cap;

    char **arena_blocks;
    uint32_t nblocks;
    uint32_t arena_used; /* 当前块已用字节 */
};

htable_t *htable_new(void) {
    htable_t *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->cap = 16;
    t->slots = calloc(t->cap, sizeof(Slot));
    if (!t->slots) {
        free(t);
        return NULL;
    }
    return t;
}

static void free_storage(htable_t *t) {
    for (uint32_t i = 0; i < t->nblocks; i++) free(t->arena_blocks[i]);
    free(t->arena_blocks);
    for (uint32_t i = 0; i < t->ext_n; i++) free(t->ext_keys[i].key);
    free(t->ext_keys);
}

void htable_free(htable_t *t) {
    if (!t) return;
    free_storage(t);
    free(t->slots);
    free(t);
}

void htable_clear(htable_t *t) {
    free_storage(t);
    memset(t->slots, 0, t->cap * sizeof(Slot));
    t->ext_keys = NULL;
    t->ext_n = t->ext_cap = 0;
    t->arena_blocks = NULL;
    t->nblocks = t->arena_used = 0;
    t->used = t->live = 0;
}

size_t htable_size(const htable_t *t) { return t->live; }

/* 长值拷进值 arena，输出 < 2^31 的 (块号<<16|偏移) 定位码。
 * 块本身永不移动，故历史 get 返回的指针在表生命周期内稳定。 */
static int arena_put(htable_t *t, const char *s, size_t len,
                     uint32_t *loc_out) {
    uint32_t need = (uint32_t)len + 1;

    if (need > ARENA_BLOCK) { /* 超长值单独占一块 */
        if (t->nblocks == ARENA_MAX_BLOCKS) return -1;
        char *big = malloc(need);
        if (!big) return -1;
        memcpy(big, s, need);
        char **grown = realloc(t->arena_blocks,
                               (t->nblocks + 1) * sizeof(char *));
        if (!grown) {
            free(big);
            return -1;
        }
        t->arena_blocks = grown;
        t->arena_blocks[t->nblocks] = big;
        *loc_out = t->nblocks << 16;
        t->nblocks++;
        t->arena_used = ARENA_BLOCK;
        return 0;
    }

    if (t->nblocks == 0 || t->arena_used + need > ARENA_BLOCK) {
        if (t->nblocks == ARENA_MAX_BLOCKS) return -1;
        char *block = malloc(ARENA_BLOCK);
        if (!block) return -1;
        char **grown = realloc(t->arena_blocks,
                               (t->nblocks + 1) * sizeof(char *));
        if (!grown) {
            free(block);
            return -1;
        }
        t->arena_blocks = grown;
        t->arena_blocks[t->nblocks] = block;
        t->nblocks++;
        t->arena_used = 0;
    }
    *loc_out = ((t->nblocks - 1) << 16) | t->arena_used;
    memcpy(t->arena_blocks[t->nblocks - 1] + t->arena_used, s, need);
    t->arena_used += need;
    return 0;
}

static const char *arena_get(const htable_t *t, uint32_t loc) {
    loc = VAL_ARENA_LOC(loc);
    return t->arena_blocks[loc >> 16] + (loc & 0xffffu);
}

static int key_eq(const htable_t *t, const Slot *sl, const char *key,
                  size_t klen) {
    if (sl->key_ref == KEY_INLINE) {
        if (klen > INLINE_CAP) return 0;
        return memcmp(sl->key, key, klen + 1) == 0;
    }
    const ExtKey *ek = &t->ext_keys[KEY_EXT_IDX(sl->key_ref)];
    return ek->len == klen && memcmp(ek->key, key, klen) == 0;
}

/*
 * 沿探测链找键。
 * 找到：*found=1，返回槽下标。
 * 没找到：*found=0，返回可插入位置（优先复用沿途首个墓碑，
 *         否则返回终止探测的空槽）。
 */
static uint32_t find_slot(const htable_t *t, const char *key, size_t klen,
                          uint32_t hash, int *found) {
    uint32_t mask = t->cap - 1;
    uint32_t i = hash & mask;
    uint32_t first_tomb = UINT32_MAX;
    for (;;) {
        const Slot *sl = &t->slots[i];
        if (sl->hash == 0) { /* EMPTY：目标不可能在更远处 */
            *found = 0;
            return first_tomb != UINT32_MAX ? first_tomb : i;
        }
        if (sl->hash == TOMBSTONE) {
            if (first_tomb == UINT32_MAX) first_tomb = i;
        } else if (sl->hash == hash && key_eq(t, sl, key, klen)) {
            *found = 1;
            return i;
        }
        i = (i + 1) & mask;
    }
}

static int install_ext_key(htable_t *t, const char *key, size_t klen,
                           uint32_t *ref_out) {
    if (t->ext_n == t->ext_cap) {
        uint32_t ncap = t->ext_cap ? t->ext_cap * 2 : 16;
        ExtKey *grown = realloc(t->ext_keys, ncap * sizeof(ExtKey));
        if (!grown) return -1;
        t->ext_keys = grown;
        t->ext_cap = ncap;
    }
    char *dup = malloc(klen + 1);
    if (!dup) return -1;
    memcpy(dup, key, klen + 1);
    t->ext_keys[t->ext_n].key = dup;
    t->ext_keys[t->ext_n].len = klen;
    *ref_out = t->ext_n++;
    return 0;
}

/* 扩容并 rehash：墓碑全部丢弃，存活条目按新表长重新探测落位。 */
static int rehash(htable_t *t) {
    uint32_t old_cap = t->cap;
    Slot *old = t->slots;
    uint32_t ncap = old_cap * 2;
    Slot *ns = calloc(ncap, sizeof(Slot));
    if (!ns) return -1;
    uint32_t mask = ncap - 1;
    uint32_t live = 0;
    for (uint32_t j = 0; j < old_cap; j++) {
        if (old[j].hash == 0 || old[j].hash == TOMBSTONE) continue;
        uint32_t i = old[j].hash & mask;
        while (ns[i].hash != 0) i = (i + 1) & mask;
        ns[i] = old[j];
        live++;
    }
    free(old);
    t->slots = ns;
    t->cap = ncap;
    t->used = live;
    t->live = live;
    return 0;
}

/* 值落槽：短值内联，长值进 arena。返回 -1 仅在内存分配失败时。 */
static int store_value(htable_t *t, Slot *sl, const char *value,
                       size_t vlen) {
    if (vlen <= INLINE_CAP) {
        memcpy(sl->val, value, vlen + 1);
        sl->val_loc = VAL_INLINE;
        return 0;
    }
    uint32_t loc;
    if (arena_put(t, value, vlen, &loc) != 0) return -1;
    sl->val_loc = loc; /* 保证最高位为 0，与 VAL_INLINE 不冲突 */
    return 0;
}

int htable_put(htable_t *t, const char *key, const char *value) {
    if (!t || !key || !*key || !value) return -1;
    size_t klen = strlen(key);
    size_t vlen = strlen(value);
    if (klen > INLINE_CAP && t->ext_n >= EXT_MAX) return -1;

    /* used 含墓碑；负载到 0.7 就扩容，rehash 同时清墓碑 */
    if ((uint64_t)(t->used + 1) * LOAD_DEN > (uint64_t)t->cap * LOAD_NUM) {
        if (rehash(t) != 0) return -1;
    }

    uint32_t hash = htable_hash(key);
    int found;
    uint32_t idx = find_slot(t, key, klen, hash, &found);
    Slot *sl = &t->slots[idx];

    if (found) { /* 键已存在：只换值，键与槽位不动；旧 arena 值自然滞留 */
        if (store_value(t, sl, value, vlen) != 0) return -1;
        return 0;
    }

    if (klen <= INLINE_CAP) {
        sl->key_ref = KEY_INLINE;
        memcpy(sl->key, key, klen + 1);
    } else {
        uint32_t ref;
        if (install_ext_key(t, key, klen, &ref) != 0) return -1;
        sl->key_ref = ref;
    }
    if (store_value(t, sl, value, vlen) != 0) return -1;

    int was_empty = (sl->hash == 0); /* 复用墓碑时 used 已计过 */
    sl->hash = hash;
    t->live++;
    if (was_empty) t->used++;
    return 1;
}

const char *htable_get(htable_t *t, const char *key) {
    if (!t || !key || !*key) return NULL;
    size_t klen = strlen(key);
    uint32_t hash = htable_hash(key);
    int found;
    uint32_t idx = find_slot(t, key, klen, hash, &found);
    if (!found) return NULL;
    const Slot *sl = &t->slots[idx];
    return (sl->val_loc == VAL_INLINE) ? sl->val : arena_get(t, sl->val_loc);
}

int htable_del(htable_t *t, const char *key) {
    if (!t || !key || !*key) return 0;
    size_t klen = strlen(key);
    uint32_t hash = htable_hash(key);
    int found;
    uint32_t idx = find_slot(t, key, klen, hash, &found);
    if (!found) return 0;
    Slot *sl = &t->slots[idx];
    /* 外部键副本延迟到 clear/free 统一释放，避免下标挪动 */
    sl->hash = TOMBSTONE;
    sl->key_ref = 0;
    sl->val_loc = 0;
    t->live--;
    return 1;
}
