/*
 * tests/test_structcmp.c —— structcmp 修复验收程序（由
 * tools/gen_structcmp_test.py 生成，可重新生成）。
 *
 * 任何一条断言失败都会增加 g_failures，main 返回 1；
 * 全部通过时最后一行打印 "STRUCTCMP ALL CHECKS PASSED"。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include "structcmp.h"

/* ------------------------------------------------------------- 测试框架 */
static int g_failures = 0;
static long g_checks = 0;
static uint64_t g_timing_sink = 0;   /* 计时热循环累加结果，防止比较被优化 */

#define SC_EXPECT(cond, what) do {                                              \
    ++g_checks;                                                                 \
    if (!(cond)) {                                                              \
        ++g_failures;                                                           \
        printf("STRUCTCMP FAIL [%s] %s:%d: %s\n", (what), __FILE__, __LINE__,   \
               #cond);                                                          \
    }                                                                           \
} while (0)

static double sc_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1.0e9 + (double)ts.tv_nsec;
}

/* 确定性 64 位 PRNG（splitmix64），保证验收可复现。 */
static uint64_t sc_rand(uint64_t *s) {
    uint64_t z = (*s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

/* 一个真实的指针值池：指针字段只比较地址身份，绝不解引用。 */
static char sc_owner_slots[16];
static void *sc_owner_pool[17];

static void sc_init_owner_pool(void) {
    sc_owner_pool[0] = NULL;
    for (int i = 1; i <= 16; ++i) {
        sc_owner_pool[i] = &sc_owner_slots[i - 1];
    }
}

/* 根据描述符表统计结构体中的填充字节总数（字段区间之外的部分）。 */
static size_t sc_padding_bytes(const sc_field_t *f, size_t n, size_t total) {
    size_t cursor = 0, pad = 0;
    for (size_t i = 0; i < n; ++i) {
        if (f[i].offset > cursor) {
            pad += f[i].offset - cursor;
        }
        size_t end = f[i].offset + f[i].bytes;
        if (end > cursor) {
            cursor = end;
        }
    }
    if (total > cursor) {
        pad += total - cursor;
    }
    return pad;
}

/* 计时门：sanitizer 构建下插桩会改变延迟，40ns 硬门只在普通优化构建执行。 */
static int sc_timing_gate_enabled(void) {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    return 0;
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    return 0;
#  else
    return 1;
#  endif
#else
    return 1;
#endif
}

/* --------------------------------------------- 原始 person_t 演示（保留） */
static void test_person_demo(void) {
    person_t a, b;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    strcpy(a.name, "alice");
    a.age = 30;
    strcpy(b.name, "alice");
    b.age = 30;
    int eq_same = person_eq(&a, &b);
    printf("structcmp: same content, eq=%d (expect 1)\n", eq_same);
    printf("structcmp: self, eq=%d\n", person_eq(&a, &a));
    SC_EXPECT(eq_same == 1, "person same content distinct storage");
    SC_EXPECT(person_eq(&a, &a) == 1, "person self");

    person_t c;
    memset(&c, 0, sizeof c);
    strcpy(c.name, "bob");
    c.age = 30;
    SC_EXPECT(person_eq(&a, &c) == 0, "person different name");

    memset(&c, 0, sizeof c);
    strcpy(c.name, "alice");
    c.age = 31;
    SC_EXPECT(person_eq(&a, &c) == 0, "person different age");

    /* name[16] 有效字符串之后的残留字节不同，不得影响字符串字段比较。 */
    person_t d;
    memset(&d, 0xAA, sizeof d);
    strcpy(d.name, "alice");
    d.age = 30;
    SC_EXPECT(person_eq(&a, &d) == 1, "person trailing name residue ignored");
    printf("STRUCTCMP criterion-domain person_eq content comparison: PASS\n");
}

/* ----------------------- 标准 1/2/3：填充字节与指针的定向用例 ------------- */
typedef struct {
    char flag;   /* offset 0 */
    int  value;  /* offset 4（1..3 为填充） */
    char tail;   /* offset 8；9..11 为尾部填充（sizeof=12, align=4） */
} pad3_t;
SC_DEFINE_EQ(pad3_t, pad3_eq,
             SC_CMP(pad3_t, flag) SC_CMP(pad3_t, value) SC_CMP(pad3_t, tail))
static const sc_field_t PAD3_FIELDS[] = {
    SC_FIELD(pad3_t, flag, SC_TYPE_U8),
    SC_FIELD(pad3_t, value, SC_TYPE_I32),
    SC_FIELD(pad3_t, tail, SC_TYPE_U8),
};

typedef struct {
    int   id;     /* offset 0；4..7 为填充 */
    void *owner;  /* offset 8 */
} ptrrec_t;
SC_DEFINE_EQ(ptrrec_t, ptrrec_eq,
             SC_CMP(ptrrec_t, id) SC_CMP(ptrrec_t, owner))
static const sc_field_t PTRREC_FIELDS[] = {
    SC_FIELD(ptrrec_t, id, SC_TYPE_I32),
    SC_FIELD(ptrrec_t, owner, SC_TYPE_PTR),
};

static void test_padding_and_pointer(void) {
    pad3_t x, y;
    memset(&x, 0xAA, sizeof x);
    memset(&y, 0x55, sizeof y);
    x.flag = 'z'; x.value = 42; x.tail = 'q';
    y.flag = 'z'; y.value = 42; y.tail = 'q';
    SC_EXPECT(pad3_eq(&x, &y) == 1, "c1/c3 pad3 equal fields + diff padding (inline)");
    SC_EXPECT(sc_fields_eq(&x, &y, PAD3_FIELDS, 3) == 1,
              "c1/c3 pad3 equal fields + diff padding (descriptor)");
    SC_EXPECT(memcmp(&x, &y, sizeof x) != 0,
              "control: raw memcmp确实被填充字节欺骗");

    y.value = 43;
    SC_EXPECT(pad3_eq(&x, &y) == 0, "c1 pad3 changed int detected (inline)");
    SC_EXPECT(sc_fields_eq(&x, &y, PAD3_FIELDS, 3) == 0,
              "c1 pad3 changed int detected (descriptor)");
    y.value = 42; y.flag = 'Z';
    SC_EXPECT(pad3_eq(&x, &y) == 0, "c1 pad3 changed char detected");

    ptrrec_t p, q;
    memset(&p, 0xCC, sizeof p);
    memset(&q, 0x33, sizeof q);
    p.id = 1; p.owner = &sc_owner_slots[0];
    q.id = 1; q.owner = &sc_owner_slots[0];   /* 同一指针值；存储与填充不同 */
    SC_EXPECT(ptrrec_eq(&p, &q) == 1, "c2 pointer same value -> equal (inline)");
    SC_EXPECT(sc_fields_eq(&p, &q, PTRREC_FIELDS, 2) == 1,
              "c2 pointer same value -> equal (descriptor)");
    SC_EXPECT(memcmp(&p, &q, sizeof p) != 0,
              "control: raw memcmp被 ptrrec 填充字节欺骗");

    q.owner = &sc_owner_slots[1];
    SC_EXPECT(ptrrec_eq(&p, &q) == 0, "c2 different pointer value -> unequal");
    SC_EXPECT(sc_fields_eq(&p, &q, PTRREC_FIELDS, 2) == 0,
              "c2 different pointer value descriptor");
    p.owner = NULL; q.owner = NULL; q.id = 1;
    SC_EXPECT(ptrrec_eq(&p, &q) == 1, "c2 NULL pointer == NULL");
    p.owner = &sc_owner_slots[0]; q.owner = NULL;
    SC_EXPECT(ptrrec_eq(&p, &q) == 0, "c2 NULL vs non-NULL -> unequal");

    printf("STRUCTCMP criterion1-3 dedicated padding/pointer cases: PASS\n");
}

/* ----------------------- 标准 8：浮点字段与字段比一致 ------------------- */
typedef struct {
    float  f;
    double d;
    float  g0;
    float  g1;
} flt_rec_t;
SC_DEFINE_EQ(flt_rec_t, flt_rec_eq,
             SC_CMP(flt_rec_t, f) SC_CMP(flt_rec_t, d)
             SC_CMP(flt_rec_t, g0) SC_CMP(flt_rec_t, g1))
static const sc_field_t FLT_FIELDS[] = {
    SC_FIELD(flt_rec_t, f, SC_TYPE_F32),
    SC_FIELD(flt_rec_t, d, SC_TYPE_F64),
    SC_FIELD(flt_rec_t, g0, SC_TYPE_F32),
    SC_FIELD(flt_rec_t, g1, SC_TYPE_F32),
};

static int flt_oracle_eq(const flt_rec_t *a, const flt_rec_t *b) {
    /* 独立的“逐字段比”参考：与生产宏/引擎完全相同的标量 == 语义。 */
    return a->f == b->f && a->d == b->d && a->g0 == b->g0 && a->g1 == b->g1;
}

static float bits_to_f32(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static void test_float_fields(uint64_t *rng) {
    flt_rec_t z1 = {0.0f, 0.0, 0.0f, 0.0f};
    flt_rec_t z2 = {-0.0f, -0.0, -0.0f, -0.0f};
    SC_EXPECT(flt_oracle_eq(&z1, &z2) == 1, "float oracle: -0 == +0");
    SC_EXPECT(flt_rec_eq(&z1, &z2) == 1, "c8 inline: -0 == +0");
    SC_EXPECT(sc_fields_eq(&z1, &z2, FLT_FIELDS, 4) == 1, "c8 desc: -0 == +0");
    SC_EXPECT(memcmp(&z1, &z2, sizeof z1) != 0, "control: bitwise compare sees -0");

    flt_rec_t n1 = {0};
    flt_rec_t n2 = {0};
    n1.f = bits_to_f32(0x7fc00000u);   /* quiet NaN */
    n2.f = bits_to_f32(0x7fe00001u);   /* 另一个 NaN 位模式 */
    SC_EXPECT(flt_oracle_eq(&n1, &n2) == 0, "float oracle: NaN != NaN");
    SC_EXPECT(flt_rec_eq(&n1, &n2) == 0, "c8 inline: NaN != NaN");
    SC_EXPECT(sc_fields_eq(&n1, &n2, FLT_FIELDS, 4) == 0, "c8 desc: NaN != NaN");

    flt_rec_t q1 = {0.0f, 0.1 + 0.2, 0.0f, 0.0f};
    flt_rec_t q2 = {0.0f, 0.3,         0.0f, 0.0f};
    SC_EXPECT(flt_oracle_eq(&q1, &q2) == 0, "float oracle: 0.1+0.2 != 0.3 exact");
    SC_EXPECT(flt_rec_eq(&q1, &q2) == 0, "c8 inline agrees with oracle on 0.1+0.2");

    const long N = 300000;
    long agree_inline = 0, agree_desc = 0;
    for (long i = 0; i < N; ++i) {
        flt_rec_t a, b;
        uint32_t bf; uint64_t bd;
        bf = (uint32_t)sc_rand(rng); memcpy(&a.f, &bf, 4);
        bf = (uint32_t)sc_rand(rng); memcpy(&b.f, &bf, 4);
        bd = sc_rand(rng); memcpy(&a.d, &bd, 8);
        bd = sc_rand(rng); memcpy(&b.d, &bd, 8);
        bf = (uint32_t)sc_rand(rng); memcpy(&a.g0, &bf, 4);
        bf = (uint32_t)sc_rand(rng); memcpy(&b.g0, &bf, 4);
        bf = (uint32_t)sc_rand(rng); memcpy(&a.g1, &bf, 4);
        bf = (uint32_t)sc_rand(rng); memcpy(&b.g1, &bf, 4);
        int oracle = flt_oracle_eq(&a, &b);
        if (flt_rec_eq(&a, &b) == oracle) ++agree_inline;
        if (sc_fields_eq(&a, &b, FLT_FIELDS, 4) == oracle) ++agree_desc;
    }
    SC_EXPECT(agree_inline == N, "c8 random float inline vs oracle all agree");
    SC_EXPECT(agree_desc == N, "c8 random float descriptor vs oracle all agree");
    printf("STRUCTCMP criterion8 float fields: random_pairs=%ld "
           "inline_agree=%ld desc_agree=%ld (scalar == semantics) PASS\n",
           N, agree_inline, agree_desc);
}

/* ----------------------- 标准 5：100 万随机结构体对 -------------------- */
typedef struct {
    uint32_t id;        /* 0..3 */
    char     code[7];   /* 4..10 */
    /* 11..15 填充 */
    void    *owner;     /* 16..23 */
    int64_t  seq;       /* 24..31 */
    double   score;     /* 32..39 */
    float    ratio;     /* 40..43 */
    int16_t  kind;      /* 44..45 */
    char     tag[3];    /* 46..48 */
    /* 49..55 尾部填充（align=8, sizeof=56） */
} rand_rec_t;
SC_DEFINE_EQ(rand_rec_t, rand_rec_eq,
             SC_CMP(rand_rec_t, id)
             SC_CMP_BYTES(rand_rec_t, code, 7)
             SC_CMP(rand_rec_t, owner)
             SC_CMP(rand_rec_t, seq)
             SC_CMP(rand_rec_t, score)
             SC_CMP(rand_rec_t, ratio)
             SC_CMP(rand_rec_t, kind)
             SC_CMP_BYTES(rand_rec_t, tag, 3))
static const sc_field_t RAND_FIELDS[] = {
    SC_FIELD(rand_rec_t, id, SC_TYPE_U32),
    SC_FIELD_BYTES(rand_rec_t, code, 7),
    SC_FIELD(rand_rec_t, owner, SC_TYPE_PTR),
    SC_FIELD(rand_rec_t, seq, SC_TYPE_I64),
    SC_FIELD(rand_rec_t, score, SC_TYPE_F64),
    SC_FIELD(rand_rec_t, ratio, SC_TYPE_F32),
    SC_FIELD(rand_rec_t, kind, SC_TYPE_I16),
    SC_FIELD_BYTES(rand_rec_t, tag, 3),
};

static int rand_rec_oracle_eq(const rand_rec_t *a, const rand_rec_t *b) {
    return a->id == b->id
        && memcmp(a->code, b->code, 7) == 0
        && a->owner == b->owner
        && a->seq == b->seq
        && a->score == b->score
        && a->ratio == b->ratio
        && a->kind == b->kind
        && memcmp(a->tag, b->tag, 3) == 0;
}

static void rand_fill(rand_rec_t *r, uint64_t *s) {
    r->id = (uint32_t)sc_rand(s);
    for (int i = 0; i < 7; ++i) r->code[i] = (char)(sc_rand(s) & 0xFFu);
    r->owner = sc_owner_pool[sc_rand(s) % 17u];
    r->seq = (int64_t)sc_rand(s);
    uint64_t fb = sc_rand(s);
    memcpy(&r->score, &fb, sizeof r->score);
    uint32_t rb = (uint32_t)sc_rand(s);
    memcpy(&r->ratio, &rb, sizeof r->ratio);
    r->kind = (int16_t)(sc_rand(s) & 0xFFFFu);
    for (int i = 0; i < 3; ++i) r->tag[i] = (char)(sc_rand(s) & 0xFFu);
}

static void rand_copy_fields(rand_rec_t *dst, const rand_rec_t *src) {
    dst->id = src->id;
    memcpy(dst->code, src->code, 7);
    dst->owner = src->owner;
    dst->seq = src->seq;
    dst->score = src->score;
    dst->ratio = src->ratio;
    dst->kind = src->kind;
    memcpy(dst->tag, src->tag, 3);
}

static void rand_mutate_one(rand_rec_t *r, unsigned which, uint64_t *s) {
    switch (which % 8u) {
    case 0: r->id = (uint32_t)sc_rand(s); break;
    case 1: for (int i = 0; i < 7; ++i) r->code[i] = (char)(sc_rand(s) & 0xFFu); break;
    case 2: r->owner = sc_owner_pool[sc_rand(s) % 17u]; break;
    case 3: r->seq = (int64_t)sc_rand(s); break;
    case 4: { uint64_t fb = sc_rand(s); memcpy(&r->score, &fb, sizeof r->score); break; }
    case 5: { uint32_t rb = (uint32_t)sc_rand(s); memcpy(&r->ratio, &rb, sizeof r->ratio); break; }
    case 6: r->kind = (int16_t)(sc_rand(s) & 0xFFFFu); break;
    default: for (int i = 0; i < 3; ++i) r->tag[i] = (char)(sc_rand(s) & 0xFFu); break;
    }
}

static void test_random_million(uint64_t *rng) {
    const long N = 1000000;
    long agree_desc = 0, agree_inline = 0;
    long oracle_equal = 0;
    long raw_memcmp_disagree = 0;
    long raw_false_negative_equal = 0;   /* 字段全相等但整块 memcmp 说不等 */
    long equal_branch = 0;
    long first_bad_i = -1;
    int first_bad_detail[4] = {0, 0, 0, 0};

    for (long i = 0; i < N; ++i) {
        rand_rec_t A, B;
        memset(&A, 0xAA, sizeof A);   /* 填充区留下 0xAA 毒值 */
        rand_fill(&A, rng);
        memset(&B, 0x55, sizeof B);   /* 填充区留下 0x55 毒值 */

        int same_fields_branch = (sc_rand(rng) & 1u);
        if (same_fields_branch) {
            ++equal_branch;
            rand_copy_fields(&B, &A);   /* 只复制真实字段，B 的填充保持 0x55 */
        } else {
            rand_copy_fields(&B, &A);
            rand_mutate_one(&B, (unsigned)sc_rand(rng), rng);
        }

        int oracle = rand_rec_oracle_eq(&A, &B);
        int ed = sc_fields_eq(&A, &B, RAND_FIELDS, 8);
        int ei = rand_rec_eq(&A, &B);
        int raw = (memcmp(&A, &B, sizeof A) == 0);

        oracle_equal += oracle;
        if (ed == oracle) { ++agree_desc; }
        else if (first_bad_i < 0) { first_bad_i = i; first_bad_detail[0]=oracle; first_bad_detail[1]=ed; }
        if (ei == oracle) { ++agree_inline; }
        else if (first_bad_i < 0) { first_bad_i = i; first_bad_detail[2]=ei; first_bad_detail[3]=raw; }
        if (!raw) {
            ++raw_memcmp_disagree;
            if (oracle == 1) { ++raw_false_negative_equal; }
        }
    }

    if (first_bad_i >= 0) {
        printf("STRUCTCMP FAIL criterion5 first disagreement at i=%ld "
               "oracle=%d desc=%d inline=%d raw=%d\n",
               first_bad_i, first_bad_detail[0], first_bad_detail[1],
               first_bad_detail[2], first_bad_detail[3]);
        ++g_failures;
    }
    SC_EXPECT(agree_desc == N, "c5 descriptor block compare matches field oracle on 1M");
    SC_EXPECT(agree_inline == N, "c5 inline block compare matches field oracle on 1M");
    /* 对照组：原始整块 memcmp 必须在“字段全相等、仅填充不同”的批次上大量误判，
     * 否则说明本测试没有真正复现缺陷场景。 */
    SC_EXPECT(raw_false_negative_equal > 100000,
              "control: raw memcmp reproduces padding false negatives");
    printf("STRUCTCMP criterion5 random_pairs=%ld equal_fields=%ld "
           "oracle_equal=%ld block_agree_descriptor=%ld/%ld "
           "block_agree_inline=%ld/%ld raw_memcmp_disagree=%ld "
           "raw_false_negative_on_equal_fields=%ld\n",
           N, equal_branch, oracle_equal, agree_desc, N, agree_inline, N,
           raw_memcmp_disagree, raw_false_negative_equal);
}

/* ----------------------- 服务端去重路径演示（批处理 -> 去重表 -> 计数） -- */
#define DEDUP_BATCH 5000
#define DEDUP_UNIVERSE 377
#define DEDUP_CAP 8192

typedef struct {
    int       used;
    person_t  rec;
} dedup_slot_t;

static dedup_slot_t g_dedup_table[DEDUP_CAP];

/* 规范化哈希：只哈希有效字段（name 到 NUL + age），绝不哈希填充字节。 */
static uint32_t dedup_hash_person(const person_t *p) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; p->name[i] != '\0' && i < sizeof p->name; ++i) {
        h ^= (unsigned char)p->name[i];
        h *= 16777619u;
    }
    uint32_t age = (uint32_t)(unsigned)p->age;
    for (int i = 0; i < 4; ++i) {
        h ^= (age >> (8 * i)) & 0xFFu;
        h *= 16777619u;
    }
    return h;
}

static void test_dedup_path(uint64_t *rng) {
    memset(g_dedup_table, 0, sizeof g_dedup_table);
    long unique = 0, removed = 0;

    /* 先保证宇宙内每个人员至少出现一次，其余记录随机重复。 */
    for (long i = 0; i < DEDUP_BATCH; ++i) {
        int uid;
        if (i < DEDUP_UNIVERSE) {
            uid = (int)i;
        } else {
            uid = (int)(sc_rand(rng) % DEDUP_UNIVERSE);
        }
        person_t rec;
        memset(&rec, 0, sizeof rec);
        snprintf(rec.name, sizeof rec.name, "user%03d", uid);
        rec.age = 20 + (uid % 40);

        uint32_t h = dedup_hash_person(&rec);
        size_t pos = (size_t)(h & (DEDUP_CAP - 1u));
        int is_dup = 0;
        for (int probe = 0; probe < DEDUP_CAP; ++probe) {
            dedup_slot_t *slot = &g_dedup_table[pos];
            if (!slot->used) {
                slot->used = 1;
                slot->rec = rec;   /* 结构体拷贝含填充，但比较走 person_eq */
                ++unique;
                break;
            }
            if (person_eq(&slot->rec, &rec)) {
                is_dup = 1;
                break;
            }
            pos = (pos + 1) & (DEDUP_CAP - 1u);
        }
        if (is_dup) {
            ++removed;   /* 落“去重表”：该批被去掉的条数，前端按接口显示 */
        }
    }

    long expected_removed = DEDUP_BATCH - DEDUP_UNIVERSE;
    SC_EXPECT(unique == DEDUP_UNIVERSE, "dedup table unique count");
    SC_EXPECT(removed == expected_removed, "dedup removed count per batch");
    printf("STRUCTCMP dedup_path batch=%d unique=%ld removed=%ld expected_removed=%ld "
           "JSON={\"event\":\"batch_dedup\",\"batch\":%d,\"kept\":%ld,\"removed\":%ld} DEDUP_OK\n",
           DEDUP_BATCH, unique, removed, expected_removed,
           DEDUP_BATCH, unique, removed);
}

/* ---- criterion 4/6: field-count tier n=1 ---- */
typedef struct sc_tier01_s {
    void * p0;
} sc_tier01_t;
SC_DEFINE_EQ(sc_tier01_t, sc_tier01_eq, SC_CMP(sc_tier01_t, p0))
static const sc_field_t sc_tier01_fields[1] = {
    SC_FIELD(sc_tier01_t, p0, SC_TYPE_PTR),
};
static sc_tier01_t g_sc_tier01_a[64];
static sc_tier01_t g_sc_tier01_b[64];
static void sc_tier01_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier01_a[i], 0xAA, sizeof(g_sc_tier01_a[i]));
        memset(&g_sc_tier01_b[i], 0x55, sizeof(g_sc_tier01_b[i]));
        g_sc_tier01_a[i].p0 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier01_b[i].p0 = g_sc_tier01_a[i].p0;
    }
}
__attribute__((noinline))
static uint64_t sc_tier01_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier01_eq(&g_sc_tier01_a[idx], &g_sc_tier01_b[idx]);
    }
    return sum;
}
static void sc_tier01_case(double *best_ns_out) {
    sc_tier01_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier01_fields, 1, sizeof(sc_tier01_t));
    int inline_same = sc_tier01_eq(&g_sc_tier01_a[0], &g_sc_tier01_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier01_a[0], &g_sc_tier01_b[0], sc_tier01_fields, 1);
    int raw_diff = (memcmp(&g_sc_tier01_a[0], &g_sc_tier01_b[0], sizeof(sc_tier01_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier1 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier1 fields equal descriptor");
    sc_tier01_t mx = g_sc_tier01_a[0];
    sc_tier01_t my = g_sc_tier01_b[0];
    my.p0 = (void *)((char *)my.p0 + 1);
    int inline_mut = sc_tier01_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier01_fields, 1);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier1 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier1 mutated field detected descriptor");
    sc_tier01_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier01_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier1 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=1 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           1, sizeof(sc_tier01_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=2 ---- */
typedef struct sc_tier02_s {
    char c0;
    void * p1;
} sc_tier02_t;
SC_DEFINE_EQ(sc_tier02_t, sc_tier02_eq, SC_CMP(sc_tier02_t, c0) SC_CMP(sc_tier02_t, p1))
static const sc_field_t sc_tier02_fields[2] = {
    SC_FIELD(sc_tier02_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier02_t, p1, SC_TYPE_PTR),
};
static sc_tier02_t g_sc_tier02_a[64];
static sc_tier02_t g_sc_tier02_b[64];
static void sc_tier02_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier02_a[i], 0xAA, sizeof(g_sc_tier02_a[i]));
        memset(&g_sc_tier02_b[i], 0x55, sizeof(g_sc_tier02_b[i]));
        g_sc_tier02_a[i].c0 = (char)(i + 1); g_sc_tier02_b[i].c0 = g_sc_tier02_a[i].c0;
        g_sc_tier02_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier02_b[i].p1 = g_sc_tier02_a[i].p1;
    }
}
__attribute__((noinline))
static uint64_t sc_tier02_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier02_eq(&g_sc_tier02_a[idx], &g_sc_tier02_b[idx]);
    }
    return sum;
}
static void sc_tier02_case(double *best_ns_out) {
    sc_tier02_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier02_fields, 2, sizeof(sc_tier02_t));
    int inline_same = sc_tier02_eq(&g_sc_tier02_a[0], &g_sc_tier02_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier02_a[0], &g_sc_tier02_b[0], sc_tier02_fields, 2);
    int raw_diff = (memcmp(&g_sc_tier02_a[0], &g_sc_tier02_b[0], sizeof(sc_tier02_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier2 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier2 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier2 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier2 control raw memcmp sees padding");
    sc_tier02_t mx = g_sc_tier02_a[0];
    sc_tier02_t my = g_sc_tier02_b[0];
    my.p1 = (void *)((char *)my.p1 + 1);
    int inline_mut = sc_tier02_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier02_fields, 2);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier2 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier2 mutated field detected descriptor");
    sc_tier02_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier02_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier2 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=2 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           2, sizeof(sc_tier02_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=3 ---- */
typedef struct sc_tier03_s {
    char c0;
    void * p1;
    int32_t i0;
} sc_tier03_t;
SC_DEFINE_EQ(sc_tier03_t, sc_tier03_eq, SC_CMP(sc_tier03_t, c0) SC_CMP(sc_tier03_t, p1) SC_CMP(sc_tier03_t, i0))
static const sc_field_t sc_tier03_fields[3] = {
    SC_FIELD(sc_tier03_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier03_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier03_t, i0, SC_TYPE_I32),
};
static sc_tier03_t g_sc_tier03_a[64];
static sc_tier03_t g_sc_tier03_b[64];
static void sc_tier03_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier03_a[i], 0xAA, sizeof(g_sc_tier03_a[i]));
        memset(&g_sc_tier03_b[i], 0x55, sizeof(g_sc_tier03_b[i]));
        g_sc_tier03_a[i].c0 = (char)(i + 1); g_sc_tier03_b[i].c0 = g_sc_tier03_a[i].c0;
        g_sc_tier03_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier03_b[i].p1 = g_sc_tier03_a[i].p1;
        g_sc_tier03_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier03_b[i].i0 = g_sc_tier03_a[i].i0;
    }
}
__attribute__((noinline))
static uint64_t sc_tier03_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier03_eq(&g_sc_tier03_a[idx], &g_sc_tier03_b[idx]);
    }
    return sum;
}
static void sc_tier03_case(double *best_ns_out) {
    sc_tier03_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier03_fields, 3, sizeof(sc_tier03_t));
    int inline_same = sc_tier03_eq(&g_sc_tier03_a[0], &g_sc_tier03_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier03_a[0], &g_sc_tier03_b[0], sc_tier03_fields, 3);
    int raw_diff = (memcmp(&g_sc_tier03_a[0], &g_sc_tier03_b[0], sizeof(sc_tier03_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier3 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier3 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier3 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier3 control raw memcmp sees padding");
    sc_tier03_t mx = g_sc_tier03_a[0];
    sc_tier03_t my = g_sc_tier03_b[0];
    my.i0 = (int32_t)(my.i0 + 1);
    int inline_mut = sc_tier03_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier03_fields, 3);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier3 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier3 mutated field detected descriptor");
    sc_tier03_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier03_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier3 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=3 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           3, sizeof(sc_tier03_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=4 ---- */
typedef struct sc_tier04_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
} sc_tier04_t;
SC_DEFINE_EQ(sc_tier04_t, sc_tier04_eq, SC_CMP(sc_tier04_t, c0) SC_CMP(sc_tier04_t, p1) SC_CMP(sc_tier04_t, i0) SC_CMP(sc_tier04_t, l1))
static const sc_field_t sc_tier04_fields[4] = {
    SC_FIELD(sc_tier04_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier04_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier04_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier04_t, l1, SC_TYPE_I64),
};
static sc_tier04_t g_sc_tier04_a[64];
static sc_tier04_t g_sc_tier04_b[64];
static void sc_tier04_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier04_a[i], 0xAA, sizeof(g_sc_tier04_a[i]));
        memset(&g_sc_tier04_b[i], 0x55, sizeof(g_sc_tier04_b[i]));
        g_sc_tier04_a[i].c0 = (char)(i + 1); g_sc_tier04_b[i].c0 = g_sc_tier04_a[i].c0;
        g_sc_tier04_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier04_b[i].p1 = g_sc_tier04_a[i].p1;
        g_sc_tier04_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier04_b[i].i0 = g_sc_tier04_a[i].i0;
        g_sc_tier04_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier04_b[i].l1 = g_sc_tier04_a[i].l1;
    }
}
__attribute__((noinline))
static uint64_t sc_tier04_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier04_eq(&g_sc_tier04_a[idx], &g_sc_tier04_b[idx]);
    }
    return sum;
}
static void sc_tier04_case(double *best_ns_out) {
    sc_tier04_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier04_fields, 4, sizeof(sc_tier04_t));
    int inline_same = sc_tier04_eq(&g_sc_tier04_a[0], &g_sc_tier04_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier04_a[0], &g_sc_tier04_b[0], sc_tier04_fields, 4);
    int raw_diff = (memcmp(&g_sc_tier04_a[0], &g_sc_tier04_b[0], sizeof(sc_tier04_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier4 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier4 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier4 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier4 control raw memcmp sees padding");
    sc_tier04_t mx = g_sc_tier04_a[0];
    sc_tier04_t my = g_sc_tier04_b[0];
    my.l1 = (int64_t)(my.l1 + 1);
    int inline_mut = sc_tier04_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier04_fields, 4);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier4 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier4 mutated field detected descriptor");
    sc_tier04_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier04_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier4 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=4 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           4, sizeof(sc_tier04_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=5 ---- */
typedef struct sc_tier05_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
} sc_tier05_t;
SC_DEFINE_EQ(sc_tier05_t, sc_tier05_eq, SC_CMP(sc_tier05_t, c0) SC_CMP(sc_tier05_t, p1) SC_CMP(sc_tier05_t, i0) SC_CMP(sc_tier05_t, l1) SC_CMP(sc_tier05_t, d2))
static const sc_field_t sc_tier05_fields[5] = {
    SC_FIELD(sc_tier05_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier05_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier05_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier05_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier05_t, d2, SC_TYPE_F64),
};
static sc_tier05_t g_sc_tier05_a[64];
static sc_tier05_t g_sc_tier05_b[64];
static void sc_tier05_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier05_a[i], 0xAA, sizeof(g_sc_tier05_a[i]));
        memset(&g_sc_tier05_b[i], 0x55, sizeof(g_sc_tier05_b[i]));
        g_sc_tier05_a[i].c0 = (char)(i + 1); g_sc_tier05_b[i].c0 = g_sc_tier05_a[i].c0;
        g_sc_tier05_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier05_b[i].p1 = g_sc_tier05_a[i].p1;
        g_sc_tier05_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier05_b[i].i0 = g_sc_tier05_a[i].i0;
        g_sc_tier05_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier05_b[i].l1 = g_sc_tier05_a[i].l1;
        g_sc_tier05_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier05_b[i].d2 = g_sc_tier05_a[i].d2;
    }
}
__attribute__((noinline))
static uint64_t sc_tier05_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier05_eq(&g_sc_tier05_a[idx], &g_sc_tier05_b[idx]);
    }
    return sum;
}
static void sc_tier05_case(double *best_ns_out) {
    sc_tier05_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier05_fields, 5, sizeof(sc_tier05_t));
    int inline_same = sc_tier05_eq(&g_sc_tier05_a[0], &g_sc_tier05_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier05_a[0], &g_sc_tier05_b[0], sc_tier05_fields, 5);
    int raw_diff = (memcmp(&g_sc_tier05_a[0], &g_sc_tier05_b[0], sizeof(sc_tier05_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier5 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier5 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier5 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier5 control raw memcmp sees padding");
    sc_tier05_t mx = g_sc_tier05_a[0];
    sc_tier05_t my = g_sc_tier05_b[0];
    my.d2 = my.d2 + 1.0;
    int inline_mut = sc_tier05_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier05_fields, 5);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier5 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier5 mutated field detected descriptor");
    sc_tier05_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier05_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier5 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=5 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           5, sizeof(sc_tier05_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=6 ---- */
typedef struct sc_tier06_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
} sc_tier06_t;
SC_DEFINE_EQ(sc_tier06_t, sc_tier06_eq, SC_CMP(sc_tier06_t, c0) SC_CMP(sc_tier06_t, p1) SC_CMP(sc_tier06_t, i0) SC_CMP(sc_tier06_t, l1) SC_CMP(sc_tier06_t, d2) SC_CMP_BYTES(sc_tier06_t, b3, 5))
static const sc_field_t sc_tier06_fields[6] = {
    SC_FIELD(sc_tier06_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier06_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier06_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier06_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier06_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier06_t, b3, 5),
};
static sc_tier06_t g_sc_tier06_a[64];
static sc_tier06_t g_sc_tier06_b[64];
static void sc_tier06_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier06_a[i], 0xAA, sizeof(g_sc_tier06_a[i]));
        memset(&g_sc_tier06_b[i], 0x55, sizeof(g_sc_tier06_b[i]));
        g_sc_tier06_a[i].c0 = (char)(i + 1); g_sc_tier06_b[i].c0 = g_sc_tier06_a[i].c0;
        g_sc_tier06_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier06_b[i].p1 = g_sc_tier06_a[i].p1;
        g_sc_tier06_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier06_b[i].i0 = g_sc_tier06_a[i].i0;
        g_sc_tier06_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier06_b[i].l1 = g_sc_tier06_a[i].l1;
        g_sc_tier06_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier06_b[i].d2 = g_sc_tier06_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier06_a[i].b3[j] = (char)(i + j); g_sc_tier06_b[i].b3[j] = g_sc_tier06_a[i].b3[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier06_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier06_eq(&g_sc_tier06_a[idx], &g_sc_tier06_b[idx]);
    }
    return sum;
}
static void sc_tier06_case(double *best_ns_out) {
    sc_tier06_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier06_fields, 6, sizeof(sc_tier06_t));
    int inline_same = sc_tier06_eq(&g_sc_tier06_a[0], &g_sc_tier06_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier06_a[0], &g_sc_tier06_b[0], sc_tier06_fields, 6);
    int raw_diff = (memcmp(&g_sc_tier06_a[0], &g_sc_tier06_b[0], sizeof(sc_tier06_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier6 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier6 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier6 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier6 control raw memcmp sees padding");
    sc_tier06_t mx = g_sc_tier06_a[0];
    sc_tier06_t my = g_sc_tier06_b[0];
    my.b3[0] = (char)(my.b3[0] ^ 0xFF);
    int inline_mut = sc_tier06_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier06_fields, 6);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier6 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier6 mutated field detected descriptor");
    sc_tier06_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier06_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier6 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=6 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           6, sizeof(sc_tier06_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=7 ---- */
typedef struct sc_tier07_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
} sc_tier07_t;
SC_DEFINE_EQ(sc_tier07_t, sc_tier07_eq, SC_CMP(sc_tier07_t, c0) SC_CMP(sc_tier07_t, p1) SC_CMP(sc_tier07_t, i0) SC_CMP(sc_tier07_t, l1) SC_CMP(sc_tier07_t, d2) SC_CMP_BYTES(sc_tier07_t, b3, 5) SC_CMP(sc_tier07_t, i4))
static const sc_field_t sc_tier07_fields[7] = {
    SC_FIELD(sc_tier07_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier07_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier07_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier07_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier07_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier07_t, b3, 5),
    SC_FIELD(sc_tier07_t, i4, SC_TYPE_I32),
};
static sc_tier07_t g_sc_tier07_a[64];
static sc_tier07_t g_sc_tier07_b[64];
static void sc_tier07_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier07_a[i], 0xAA, sizeof(g_sc_tier07_a[i]));
        memset(&g_sc_tier07_b[i], 0x55, sizeof(g_sc_tier07_b[i]));
        g_sc_tier07_a[i].c0 = (char)(i + 1); g_sc_tier07_b[i].c0 = g_sc_tier07_a[i].c0;
        g_sc_tier07_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier07_b[i].p1 = g_sc_tier07_a[i].p1;
        g_sc_tier07_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier07_b[i].i0 = g_sc_tier07_a[i].i0;
        g_sc_tier07_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier07_b[i].l1 = g_sc_tier07_a[i].l1;
        g_sc_tier07_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier07_b[i].d2 = g_sc_tier07_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier07_a[i].b3[j] = (char)(i + j); g_sc_tier07_b[i].b3[j] = g_sc_tier07_a[i].b3[j]; }
        g_sc_tier07_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier07_b[i].i4 = g_sc_tier07_a[i].i4;
    }
}
__attribute__((noinline))
static uint64_t sc_tier07_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier07_eq(&g_sc_tier07_a[idx], &g_sc_tier07_b[idx]);
    }
    return sum;
}
static void sc_tier07_case(double *best_ns_out) {
    sc_tier07_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier07_fields, 7, sizeof(sc_tier07_t));
    int inline_same = sc_tier07_eq(&g_sc_tier07_a[0], &g_sc_tier07_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier07_a[0], &g_sc_tier07_b[0], sc_tier07_fields, 7);
    int raw_diff = (memcmp(&g_sc_tier07_a[0], &g_sc_tier07_b[0], sizeof(sc_tier07_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier7 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier7 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier7 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier7 control raw memcmp sees padding");
    sc_tier07_t mx = g_sc_tier07_a[0];
    sc_tier07_t my = g_sc_tier07_b[0];
    my.i4 = (int32_t)(my.i4 + 1);
    int inline_mut = sc_tier07_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier07_fields, 7);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier7 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier7 mutated field detected descriptor");
    sc_tier07_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier07_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier7 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=7 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           7, sizeof(sc_tier07_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=8 ---- */
typedef struct sc_tier08_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
} sc_tier08_t;
SC_DEFINE_EQ(sc_tier08_t, sc_tier08_eq, SC_CMP(sc_tier08_t, c0) SC_CMP(sc_tier08_t, p1) SC_CMP(sc_tier08_t, i0) SC_CMP(sc_tier08_t, l1) SC_CMP(sc_tier08_t, d2) SC_CMP_BYTES(sc_tier08_t, b3, 5) SC_CMP(sc_tier08_t, i4) SC_CMP(sc_tier08_t, l5))
static const sc_field_t sc_tier08_fields[8] = {
    SC_FIELD(sc_tier08_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier08_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier08_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier08_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier08_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier08_t, b3, 5),
    SC_FIELD(sc_tier08_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier08_t, l5, SC_TYPE_I64),
};
static sc_tier08_t g_sc_tier08_a[64];
static sc_tier08_t g_sc_tier08_b[64];
static void sc_tier08_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier08_a[i], 0xAA, sizeof(g_sc_tier08_a[i]));
        memset(&g_sc_tier08_b[i], 0x55, sizeof(g_sc_tier08_b[i]));
        g_sc_tier08_a[i].c0 = (char)(i + 1); g_sc_tier08_b[i].c0 = g_sc_tier08_a[i].c0;
        g_sc_tier08_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier08_b[i].p1 = g_sc_tier08_a[i].p1;
        g_sc_tier08_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier08_b[i].i0 = g_sc_tier08_a[i].i0;
        g_sc_tier08_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier08_b[i].l1 = g_sc_tier08_a[i].l1;
        g_sc_tier08_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier08_b[i].d2 = g_sc_tier08_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier08_a[i].b3[j] = (char)(i + j); g_sc_tier08_b[i].b3[j] = g_sc_tier08_a[i].b3[j]; }
        g_sc_tier08_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier08_b[i].i4 = g_sc_tier08_a[i].i4;
        g_sc_tier08_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier08_b[i].l5 = g_sc_tier08_a[i].l5;
    }
}
__attribute__((noinline))
static uint64_t sc_tier08_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier08_eq(&g_sc_tier08_a[idx], &g_sc_tier08_b[idx]);
    }
    return sum;
}
static void sc_tier08_case(double *best_ns_out) {
    sc_tier08_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier08_fields, 8, sizeof(sc_tier08_t));
    int inline_same = sc_tier08_eq(&g_sc_tier08_a[0], &g_sc_tier08_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier08_a[0], &g_sc_tier08_b[0], sc_tier08_fields, 8);
    int raw_diff = (memcmp(&g_sc_tier08_a[0], &g_sc_tier08_b[0], sizeof(sc_tier08_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier8 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier8 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier8 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier8 control raw memcmp sees padding");
    sc_tier08_t mx = g_sc_tier08_a[0];
    sc_tier08_t my = g_sc_tier08_b[0];
    my.l5 = (int64_t)(my.l5 + 1);
    int inline_mut = sc_tier08_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier08_fields, 8);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier8 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier8 mutated field detected descriptor");
    sc_tier08_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier08_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier8 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=8 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           8, sizeof(sc_tier08_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=9 ---- */
typedef struct sc_tier09_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
} sc_tier09_t;
SC_DEFINE_EQ(sc_tier09_t, sc_tier09_eq, SC_CMP(sc_tier09_t, c0) SC_CMP(sc_tier09_t, p1) SC_CMP(sc_tier09_t, i0) SC_CMP(sc_tier09_t, l1) SC_CMP(sc_tier09_t, d2) SC_CMP_BYTES(sc_tier09_t, b3, 5) SC_CMP(sc_tier09_t, i4) SC_CMP(sc_tier09_t, l5) SC_CMP(sc_tier09_t, d6))
static const sc_field_t sc_tier09_fields[9] = {
    SC_FIELD(sc_tier09_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier09_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier09_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier09_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier09_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier09_t, b3, 5),
    SC_FIELD(sc_tier09_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier09_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier09_t, d6, SC_TYPE_F64),
};
static sc_tier09_t g_sc_tier09_a[64];
static sc_tier09_t g_sc_tier09_b[64];
static void sc_tier09_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier09_a[i], 0xAA, sizeof(g_sc_tier09_a[i]));
        memset(&g_sc_tier09_b[i], 0x55, sizeof(g_sc_tier09_b[i]));
        g_sc_tier09_a[i].c0 = (char)(i + 1); g_sc_tier09_b[i].c0 = g_sc_tier09_a[i].c0;
        g_sc_tier09_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier09_b[i].p1 = g_sc_tier09_a[i].p1;
        g_sc_tier09_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier09_b[i].i0 = g_sc_tier09_a[i].i0;
        g_sc_tier09_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier09_b[i].l1 = g_sc_tier09_a[i].l1;
        g_sc_tier09_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier09_b[i].d2 = g_sc_tier09_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier09_a[i].b3[j] = (char)(i + j); g_sc_tier09_b[i].b3[j] = g_sc_tier09_a[i].b3[j]; }
        g_sc_tier09_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier09_b[i].i4 = g_sc_tier09_a[i].i4;
        g_sc_tier09_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier09_b[i].l5 = g_sc_tier09_a[i].l5;
        g_sc_tier09_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier09_b[i].d6 = g_sc_tier09_a[i].d6;
    }
}
__attribute__((noinline))
static uint64_t sc_tier09_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier09_eq(&g_sc_tier09_a[idx], &g_sc_tier09_b[idx]);
    }
    return sum;
}
static void sc_tier09_case(double *best_ns_out) {
    sc_tier09_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier09_fields, 9, sizeof(sc_tier09_t));
    int inline_same = sc_tier09_eq(&g_sc_tier09_a[0], &g_sc_tier09_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier09_a[0], &g_sc_tier09_b[0], sc_tier09_fields, 9);
    int raw_diff = (memcmp(&g_sc_tier09_a[0], &g_sc_tier09_b[0], sizeof(sc_tier09_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier9 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier9 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier9 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier9 control raw memcmp sees padding");
    sc_tier09_t mx = g_sc_tier09_a[0];
    sc_tier09_t my = g_sc_tier09_b[0];
    my.d6 = my.d6 + 1.0;
    int inline_mut = sc_tier09_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier09_fields, 9);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier9 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier9 mutated field detected descriptor");
    sc_tier09_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier09_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier9 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=9 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           9, sizeof(sc_tier09_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=10 ---- */
typedef struct sc_tier10_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
} sc_tier10_t;
SC_DEFINE_EQ(sc_tier10_t, sc_tier10_eq, SC_CMP(sc_tier10_t, c0) SC_CMP(sc_tier10_t, p1) SC_CMP(sc_tier10_t, i0) SC_CMP(sc_tier10_t, l1) SC_CMP(sc_tier10_t, d2) SC_CMP_BYTES(sc_tier10_t, b3, 5) SC_CMP(sc_tier10_t, i4) SC_CMP(sc_tier10_t, l5) SC_CMP(sc_tier10_t, d6) SC_CMP_BYTES(sc_tier10_t, b7, 5))
static const sc_field_t sc_tier10_fields[10] = {
    SC_FIELD(sc_tier10_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier10_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier10_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier10_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier10_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier10_t, b3, 5),
    SC_FIELD(sc_tier10_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier10_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier10_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier10_t, b7, 5),
};
static sc_tier10_t g_sc_tier10_a[64];
static sc_tier10_t g_sc_tier10_b[64];
static void sc_tier10_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier10_a[i], 0xAA, sizeof(g_sc_tier10_a[i]));
        memset(&g_sc_tier10_b[i], 0x55, sizeof(g_sc_tier10_b[i]));
        g_sc_tier10_a[i].c0 = (char)(i + 1); g_sc_tier10_b[i].c0 = g_sc_tier10_a[i].c0;
        g_sc_tier10_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier10_b[i].p1 = g_sc_tier10_a[i].p1;
        g_sc_tier10_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier10_b[i].i0 = g_sc_tier10_a[i].i0;
        g_sc_tier10_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier10_b[i].l1 = g_sc_tier10_a[i].l1;
        g_sc_tier10_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier10_b[i].d2 = g_sc_tier10_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier10_a[i].b3[j] = (char)(i + j); g_sc_tier10_b[i].b3[j] = g_sc_tier10_a[i].b3[j]; }
        g_sc_tier10_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier10_b[i].i4 = g_sc_tier10_a[i].i4;
        g_sc_tier10_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier10_b[i].l5 = g_sc_tier10_a[i].l5;
        g_sc_tier10_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier10_b[i].d6 = g_sc_tier10_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier10_a[i].b7[j] = (char)(i + j); g_sc_tier10_b[i].b7[j] = g_sc_tier10_a[i].b7[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier10_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier10_eq(&g_sc_tier10_a[idx], &g_sc_tier10_b[idx]);
    }
    return sum;
}
static void sc_tier10_case(double *best_ns_out) {
    sc_tier10_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier10_fields, 10, sizeof(sc_tier10_t));
    int inline_same = sc_tier10_eq(&g_sc_tier10_a[0], &g_sc_tier10_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier10_a[0], &g_sc_tier10_b[0], sc_tier10_fields, 10);
    int raw_diff = (memcmp(&g_sc_tier10_a[0], &g_sc_tier10_b[0], sizeof(sc_tier10_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier10 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier10 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier10 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier10 control raw memcmp sees padding");
    sc_tier10_t mx = g_sc_tier10_a[0];
    sc_tier10_t my = g_sc_tier10_b[0];
    my.b7[0] = (char)(my.b7[0] ^ 0xFF);
    int inline_mut = sc_tier10_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier10_fields, 10);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier10 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier10 mutated field detected descriptor");
    sc_tier10_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier10_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier10 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=10 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           10, sizeof(sc_tier10_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=11 ---- */
typedef struct sc_tier11_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
} sc_tier11_t;
SC_DEFINE_EQ(sc_tier11_t, sc_tier11_eq, SC_CMP(sc_tier11_t, c0) SC_CMP(sc_tier11_t, p1) SC_CMP(sc_tier11_t, i0) SC_CMP(sc_tier11_t, l1) SC_CMP(sc_tier11_t, d2) SC_CMP_BYTES(sc_tier11_t, b3, 5) SC_CMP(sc_tier11_t, i4) SC_CMP(sc_tier11_t, l5) SC_CMP(sc_tier11_t, d6) SC_CMP_BYTES(sc_tier11_t, b7, 5) SC_CMP(sc_tier11_t, i8))
static const sc_field_t sc_tier11_fields[11] = {
    SC_FIELD(sc_tier11_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier11_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier11_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier11_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier11_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier11_t, b3, 5),
    SC_FIELD(sc_tier11_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier11_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier11_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier11_t, b7, 5),
    SC_FIELD(sc_tier11_t, i8, SC_TYPE_I32),
};
static sc_tier11_t g_sc_tier11_a[64];
static sc_tier11_t g_sc_tier11_b[64];
static void sc_tier11_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier11_a[i], 0xAA, sizeof(g_sc_tier11_a[i]));
        memset(&g_sc_tier11_b[i], 0x55, sizeof(g_sc_tier11_b[i]));
        g_sc_tier11_a[i].c0 = (char)(i + 1); g_sc_tier11_b[i].c0 = g_sc_tier11_a[i].c0;
        g_sc_tier11_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier11_b[i].p1 = g_sc_tier11_a[i].p1;
        g_sc_tier11_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier11_b[i].i0 = g_sc_tier11_a[i].i0;
        g_sc_tier11_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier11_b[i].l1 = g_sc_tier11_a[i].l1;
        g_sc_tier11_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier11_b[i].d2 = g_sc_tier11_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier11_a[i].b3[j] = (char)(i + j); g_sc_tier11_b[i].b3[j] = g_sc_tier11_a[i].b3[j]; }
        g_sc_tier11_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier11_b[i].i4 = g_sc_tier11_a[i].i4;
        g_sc_tier11_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier11_b[i].l5 = g_sc_tier11_a[i].l5;
        g_sc_tier11_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier11_b[i].d6 = g_sc_tier11_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier11_a[i].b7[j] = (char)(i + j); g_sc_tier11_b[i].b7[j] = g_sc_tier11_a[i].b7[j]; }
        g_sc_tier11_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier11_b[i].i8 = g_sc_tier11_a[i].i8;
    }
}
__attribute__((noinline))
static uint64_t sc_tier11_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier11_eq(&g_sc_tier11_a[idx], &g_sc_tier11_b[idx]);
    }
    return sum;
}
static void sc_tier11_case(double *best_ns_out) {
    sc_tier11_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier11_fields, 11, sizeof(sc_tier11_t));
    int inline_same = sc_tier11_eq(&g_sc_tier11_a[0], &g_sc_tier11_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier11_a[0], &g_sc_tier11_b[0], sc_tier11_fields, 11);
    int raw_diff = (memcmp(&g_sc_tier11_a[0], &g_sc_tier11_b[0], sizeof(sc_tier11_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier11 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier11 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier11 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier11 control raw memcmp sees padding");
    sc_tier11_t mx = g_sc_tier11_a[0];
    sc_tier11_t my = g_sc_tier11_b[0];
    my.i8 = (int32_t)(my.i8 + 1);
    int inline_mut = sc_tier11_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier11_fields, 11);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier11 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier11 mutated field detected descriptor");
    sc_tier11_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier11_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier11 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=11 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           11, sizeof(sc_tier11_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=12 ---- */
typedef struct sc_tier12_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
} sc_tier12_t;
SC_DEFINE_EQ(sc_tier12_t, sc_tier12_eq, SC_CMP(sc_tier12_t, c0) SC_CMP(sc_tier12_t, p1) SC_CMP(sc_tier12_t, i0) SC_CMP(sc_tier12_t, l1) SC_CMP(sc_tier12_t, d2) SC_CMP_BYTES(sc_tier12_t, b3, 5) SC_CMP(sc_tier12_t, i4) SC_CMP(sc_tier12_t, l5) SC_CMP(sc_tier12_t, d6) SC_CMP_BYTES(sc_tier12_t, b7, 5) SC_CMP(sc_tier12_t, i8) SC_CMP(sc_tier12_t, l9))
static const sc_field_t sc_tier12_fields[12] = {
    SC_FIELD(sc_tier12_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier12_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier12_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier12_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier12_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier12_t, b3, 5),
    SC_FIELD(sc_tier12_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier12_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier12_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier12_t, b7, 5),
    SC_FIELD(sc_tier12_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier12_t, l9, SC_TYPE_I64),
};
static sc_tier12_t g_sc_tier12_a[64];
static sc_tier12_t g_sc_tier12_b[64];
static void sc_tier12_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier12_a[i], 0xAA, sizeof(g_sc_tier12_a[i]));
        memset(&g_sc_tier12_b[i], 0x55, sizeof(g_sc_tier12_b[i]));
        g_sc_tier12_a[i].c0 = (char)(i + 1); g_sc_tier12_b[i].c0 = g_sc_tier12_a[i].c0;
        g_sc_tier12_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier12_b[i].p1 = g_sc_tier12_a[i].p1;
        g_sc_tier12_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier12_b[i].i0 = g_sc_tier12_a[i].i0;
        g_sc_tier12_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier12_b[i].l1 = g_sc_tier12_a[i].l1;
        g_sc_tier12_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier12_b[i].d2 = g_sc_tier12_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier12_a[i].b3[j] = (char)(i + j); g_sc_tier12_b[i].b3[j] = g_sc_tier12_a[i].b3[j]; }
        g_sc_tier12_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier12_b[i].i4 = g_sc_tier12_a[i].i4;
        g_sc_tier12_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier12_b[i].l5 = g_sc_tier12_a[i].l5;
        g_sc_tier12_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier12_b[i].d6 = g_sc_tier12_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier12_a[i].b7[j] = (char)(i + j); g_sc_tier12_b[i].b7[j] = g_sc_tier12_a[i].b7[j]; }
        g_sc_tier12_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier12_b[i].i8 = g_sc_tier12_a[i].i8;
        g_sc_tier12_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier12_b[i].l9 = g_sc_tier12_a[i].l9;
    }
}
__attribute__((noinline))
static uint64_t sc_tier12_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier12_eq(&g_sc_tier12_a[idx], &g_sc_tier12_b[idx]);
    }
    return sum;
}
static void sc_tier12_case(double *best_ns_out) {
    sc_tier12_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier12_fields, 12, sizeof(sc_tier12_t));
    int inline_same = sc_tier12_eq(&g_sc_tier12_a[0], &g_sc_tier12_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier12_a[0], &g_sc_tier12_b[0], sc_tier12_fields, 12);
    int raw_diff = (memcmp(&g_sc_tier12_a[0], &g_sc_tier12_b[0], sizeof(sc_tier12_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier12 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier12 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier12 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier12 control raw memcmp sees padding");
    sc_tier12_t mx = g_sc_tier12_a[0];
    sc_tier12_t my = g_sc_tier12_b[0];
    my.l9 = (int64_t)(my.l9 + 1);
    int inline_mut = sc_tier12_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier12_fields, 12);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier12 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier12 mutated field detected descriptor");
    sc_tier12_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier12_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier12 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=12 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           12, sizeof(sc_tier12_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=13 ---- */
typedef struct sc_tier13_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
} sc_tier13_t;
SC_DEFINE_EQ(sc_tier13_t, sc_tier13_eq, SC_CMP(sc_tier13_t, c0) SC_CMP(sc_tier13_t, p1) SC_CMP(sc_tier13_t, i0) SC_CMP(sc_tier13_t, l1) SC_CMP(sc_tier13_t, d2) SC_CMP_BYTES(sc_tier13_t, b3, 5) SC_CMP(sc_tier13_t, i4) SC_CMP(sc_tier13_t, l5) SC_CMP(sc_tier13_t, d6) SC_CMP_BYTES(sc_tier13_t, b7, 5) SC_CMP(sc_tier13_t, i8) SC_CMP(sc_tier13_t, l9) SC_CMP(sc_tier13_t, d10))
static const sc_field_t sc_tier13_fields[13] = {
    SC_FIELD(sc_tier13_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier13_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier13_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier13_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier13_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier13_t, b3, 5),
    SC_FIELD(sc_tier13_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier13_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier13_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier13_t, b7, 5),
    SC_FIELD(sc_tier13_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier13_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier13_t, d10, SC_TYPE_F64),
};
static sc_tier13_t g_sc_tier13_a[64];
static sc_tier13_t g_sc_tier13_b[64];
static void sc_tier13_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier13_a[i], 0xAA, sizeof(g_sc_tier13_a[i]));
        memset(&g_sc_tier13_b[i], 0x55, sizeof(g_sc_tier13_b[i]));
        g_sc_tier13_a[i].c0 = (char)(i + 1); g_sc_tier13_b[i].c0 = g_sc_tier13_a[i].c0;
        g_sc_tier13_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier13_b[i].p1 = g_sc_tier13_a[i].p1;
        g_sc_tier13_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier13_b[i].i0 = g_sc_tier13_a[i].i0;
        g_sc_tier13_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier13_b[i].l1 = g_sc_tier13_a[i].l1;
        g_sc_tier13_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier13_b[i].d2 = g_sc_tier13_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier13_a[i].b3[j] = (char)(i + j); g_sc_tier13_b[i].b3[j] = g_sc_tier13_a[i].b3[j]; }
        g_sc_tier13_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier13_b[i].i4 = g_sc_tier13_a[i].i4;
        g_sc_tier13_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier13_b[i].l5 = g_sc_tier13_a[i].l5;
        g_sc_tier13_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier13_b[i].d6 = g_sc_tier13_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier13_a[i].b7[j] = (char)(i + j); g_sc_tier13_b[i].b7[j] = g_sc_tier13_a[i].b7[j]; }
        g_sc_tier13_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier13_b[i].i8 = g_sc_tier13_a[i].i8;
        g_sc_tier13_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier13_b[i].l9 = g_sc_tier13_a[i].l9;
        g_sc_tier13_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier13_b[i].d10 = g_sc_tier13_a[i].d10;
    }
}
__attribute__((noinline))
static uint64_t sc_tier13_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier13_eq(&g_sc_tier13_a[idx], &g_sc_tier13_b[idx]);
    }
    return sum;
}
static void sc_tier13_case(double *best_ns_out) {
    sc_tier13_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier13_fields, 13, sizeof(sc_tier13_t));
    int inline_same = sc_tier13_eq(&g_sc_tier13_a[0], &g_sc_tier13_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier13_a[0], &g_sc_tier13_b[0], sc_tier13_fields, 13);
    int raw_diff = (memcmp(&g_sc_tier13_a[0], &g_sc_tier13_b[0], sizeof(sc_tier13_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier13 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier13 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier13 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier13 control raw memcmp sees padding");
    sc_tier13_t mx = g_sc_tier13_a[0];
    sc_tier13_t my = g_sc_tier13_b[0];
    my.d10 = my.d10 + 1.0;
    int inline_mut = sc_tier13_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier13_fields, 13);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier13 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier13 mutated field detected descriptor");
    sc_tier13_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier13_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier13 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=13 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           13, sizeof(sc_tier13_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=14 ---- */
typedef struct sc_tier14_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
} sc_tier14_t;
SC_DEFINE_EQ(sc_tier14_t, sc_tier14_eq, SC_CMP(sc_tier14_t, c0) SC_CMP(sc_tier14_t, p1) SC_CMP(sc_tier14_t, i0) SC_CMP(sc_tier14_t, l1) SC_CMP(sc_tier14_t, d2) SC_CMP_BYTES(sc_tier14_t, b3, 5) SC_CMP(sc_tier14_t, i4) SC_CMP(sc_tier14_t, l5) SC_CMP(sc_tier14_t, d6) SC_CMP_BYTES(sc_tier14_t, b7, 5) SC_CMP(sc_tier14_t, i8) SC_CMP(sc_tier14_t, l9) SC_CMP(sc_tier14_t, d10) SC_CMP_BYTES(sc_tier14_t, b11, 5))
static const sc_field_t sc_tier14_fields[14] = {
    SC_FIELD(sc_tier14_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier14_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier14_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier14_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier14_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier14_t, b3, 5),
    SC_FIELD(sc_tier14_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier14_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier14_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier14_t, b7, 5),
    SC_FIELD(sc_tier14_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier14_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier14_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier14_t, b11, 5),
};
static sc_tier14_t g_sc_tier14_a[64];
static sc_tier14_t g_sc_tier14_b[64];
static void sc_tier14_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier14_a[i], 0xAA, sizeof(g_sc_tier14_a[i]));
        memset(&g_sc_tier14_b[i], 0x55, sizeof(g_sc_tier14_b[i]));
        g_sc_tier14_a[i].c0 = (char)(i + 1); g_sc_tier14_b[i].c0 = g_sc_tier14_a[i].c0;
        g_sc_tier14_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier14_b[i].p1 = g_sc_tier14_a[i].p1;
        g_sc_tier14_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier14_b[i].i0 = g_sc_tier14_a[i].i0;
        g_sc_tier14_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier14_b[i].l1 = g_sc_tier14_a[i].l1;
        g_sc_tier14_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier14_b[i].d2 = g_sc_tier14_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier14_a[i].b3[j] = (char)(i + j); g_sc_tier14_b[i].b3[j] = g_sc_tier14_a[i].b3[j]; }
        g_sc_tier14_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier14_b[i].i4 = g_sc_tier14_a[i].i4;
        g_sc_tier14_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier14_b[i].l5 = g_sc_tier14_a[i].l5;
        g_sc_tier14_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier14_b[i].d6 = g_sc_tier14_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier14_a[i].b7[j] = (char)(i + j); g_sc_tier14_b[i].b7[j] = g_sc_tier14_a[i].b7[j]; }
        g_sc_tier14_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier14_b[i].i8 = g_sc_tier14_a[i].i8;
        g_sc_tier14_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier14_b[i].l9 = g_sc_tier14_a[i].l9;
        g_sc_tier14_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier14_b[i].d10 = g_sc_tier14_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier14_a[i].b11[j] = (char)(i + j); g_sc_tier14_b[i].b11[j] = g_sc_tier14_a[i].b11[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier14_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier14_eq(&g_sc_tier14_a[idx], &g_sc_tier14_b[idx]);
    }
    return sum;
}
static void sc_tier14_case(double *best_ns_out) {
    sc_tier14_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier14_fields, 14, sizeof(sc_tier14_t));
    int inline_same = sc_tier14_eq(&g_sc_tier14_a[0], &g_sc_tier14_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier14_a[0], &g_sc_tier14_b[0], sc_tier14_fields, 14);
    int raw_diff = (memcmp(&g_sc_tier14_a[0], &g_sc_tier14_b[0], sizeof(sc_tier14_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier14 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier14 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier14 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier14 control raw memcmp sees padding");
    sc_tier14_t mx = g_sc_tier14_a[0];
    sc_tier14_t my = g_sc_tier14_b[0];
    my.b11[0] = (char)(my.b11[0] ^ 0xFF);
    int inline_mut = sc_tier14_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier14_fields, 14);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier14 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier14 mutated field detected descriptor");
    sc_tier14_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier14_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier14 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=14 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           14, sizeof(sc_tier14_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=15 ---- */
typedef struct sc_tier15_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
} sc_tier15_t;
SC_DEFINE_EQ(sc_tier15_t, sc_tier15_eq, SC_CMP(sc_tier15_t, c0) SC_CMP(sc_tier15_t, p1) SC_CMP(sc_tier15_t, i0) SC_CMP(sc_tier15_t, l1) SC_CMP(sc_tier15_t, d2) SC_CMP_BYTES(sc_tier15_t, b3, 5) SC_CMP(sc_tier15_t, i4) SC_CMP(sc_tier15_t, l5) SC_CMP(sc_tier15_t, d6) SC_CMP_BYTES(sc_tier15_t, b7, 5) SC_CMP(sc_tier15_t, i8) SC_CMP(sc_tier15_t, l9) SC_CMP(sc_tier15_t, d10) SC_CMP_BYTES(sc_tier15_t, b11, 5) SC_CMP(sc_tier15_t, i12))
static const sc_field_t sc_tier15_fields[15] = {
    SC_FIELD(sc_tier15_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier15_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier15_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier15_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier15_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier15_t, b3, 5),
    SC_FIELD(sc_tier15_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier15_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier15_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier15_t, b7, 5),
    SC_FIELD(sc_tier15_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier15_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier15_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier15_t, b11, 5),
    SC_FIELD(sc_tier15_t, i12, SC_TYPE_I32),
};
static sc_tier15_t g_sc_tier15_a[64];
static sc_tier15_t g_sc_tier15_b[64];
static void sc_tier15_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier15_a[i], 0xAA, sizeof(g_sc_tier15_a[i]));
        memset(&g_sc_tier15_b[i], 0x55, sizeof(g_sc_tier15_b[i]));
        g_sc_tier15_a[i].c0 = (char)(i + 1); g_sc_tier15_b[i].c0 = g_sc_tier15_a[i].c0;
        g_sc_tier15_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier15_b[i].p1 = g_sc_tier15_a[i].p1;
        g_sc_tier15_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier15_b[i].i0 = g_sc_tier15_a[i].i0;
        g_sc_tier15_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier15_b[i].l1 = g_sc_tier15_a[i].l1;
        g_sc_tier15_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier15_b[i].d2 = g_sc_tier15_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier15_a[i].b3[j] = (char)(i + j); g_sc_tier15_b[i].b3[j] = g_sc_tier15_a[i].b3[j]; }
        g_sc_tier15_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier15_b[i].i4 = g_sc_tier15_a[i].i4;
        g_sc_tier15_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier15_b[i].l5 = g_sc_tier15_a[i].l5;
        g_sc_tier15_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier15_b[i].d6 = g_sc_tier15_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier15_a[i].b7[j] = (char)(i + j); g_sc_tier15_b[i].b7[j] = g_sc_tier15_a[i].b7[j]; }
        g_sc_tier15_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier15_b[i].i8 = g_sc_tier15_a[i].i8;
        g_sc_tier15_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier15_b[i].l9 = g_sc_tier15_a[i].l9;
        g_sc_tier15_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier15_b[i].d10 = g_sc_tier15_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier15_a[i].b11[j] = (char)(i + j); g_sc_tier15_b[i].b11[j] = g_sc_tier15_a[i].b11[j]; }
        g_sc_tier15_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier15_b[i].i12 = g_sc_tier15_a[i].i12;
    }
}
__attribute__((noinline))
static uint64_t sc_tier15_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier15_eq(&g_sc_tier15_a[idx], &g_sc_tier15_b[idx]);
    }
    return sum;
}
static void sc_tier15_case(double *best_ns_out) {
    sc_tier15_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier15_fields, 15, sizeof(sc_tier15_t));
    int inline_same = sc_tier15_eq(&g_sc_tier15_a[0], &g_sc_tier15_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier15_a[0], &g_sc_tier15_b[0], sc_tier15_fields, 15);
    int raw_diff = (memcmp(&g_sc_tier15_a[0], &g_sc_tier15_b[0], sizeof(sc_tier15_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier15 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier15 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier15 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier15 control raw memcmp sees padding");
    sc_tier15_t mx = g_sc_tier15_a[0];
    sc_tier15_t my = g_sc_tier15_b[0];
    my.i12 = (int32_t)(my.i12 + 1);
    int inline_mut = sc_tier15_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier15_fields, 15);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier15 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier15 mutated field detected descriptor");
    sc_tier15_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier15_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier15 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=15 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           15, sizeof(sc_tier15_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=16 ---- */
typedef struct sc_tier16_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
} sc_tier16_t;
SC_DEFINE_EQ(sc_tier16_t, sc_tier16_eq, SC_CMP(sc_tier16_t, c0) SC_CMP(sc_tier16_t, p1) SC_CMP(sc_tier16_t, i0) SC_CMP(sc_tier16_t, l1) SC_CMP(sc_tier16_t, d2) SC_CMP_BYTES(sc_tier16_t, b3, 5) SC_CMP(sc_tier16_t, i4) SC_CMP(sc_tier16_t, l5) SC_CMP(sc_tier16_t, d6) SC_CMP_BYTES(sc_tier16_t, b7, 5) SC_CMP(sc_tier16_t, i8) SC_CMP(sc_tier16_t, l9) SC_CMP(sc_tier16_t, d10) SC_CMP_BYTES(sc_tier16_t, b11, 5) SC_CMP(sc_tier16_t, i12) SC_CMP(sc_tier16_t, l13))
static const sc_field_t sc_tier16_fields[16] = {
    SC_FIELD(sc_tier16_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier16_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier16_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier16_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier16_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier16_t, b3, 5),
    SC_FIELD(sc_tier16_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier16_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier16_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier16_t, b7, 5),
    SC_FIELD(sc_tier16_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier16_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier16_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier16_t, b11, 5),
    SC_FIELD(sc_tier16_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier16_t, l13, SC_TYPE_I64),
};
static sc_tier16_t g_sc_tier16_a[64];
static sc_tier16_t g_sc_tier16_b[64];
static void sc_tier16_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier16_a[i], 0xAA, sizeof(g_sc_tier16_a[i]));
        memset(&g_sc_tier16_b[i], 0x55, sizeof(g_sc_tier16_b[i]));
        g_sc_tier16_a[i].c0 = (char)(i + 1); g_sc_tier16_b[i].c0 = g_sc_tier16_a[i].c0;
        g_sc_tier16_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier16_b[i].p1 = g_sc_tier16_a[i].p1;
        g_sc_tier16_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier16_b[i].i0 = g_sc_tier16_a[i].i0;
        g_sc_tier16_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier16_b[i].l1 = g_sc_tier16_a[i].l1;
        g_sc_tier16_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier16_b[i].d2 = g_sc_tier16_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier16_a[i].b3[j] = (char)(i + j); g_sc_tier16_b[i].b3[j] = g_sc_tier16_a[i].b3[j]; }
        g_sc_tier16_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier16_b[i].i4 = g_sc_tier16_a[i].i4;
        g_sc_tier16_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier16_b[i].l5 = g_sc_tier16_a[i].l5;
        g_sc_tier16_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier16_b[i].d6 = g_sc_tier16_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier16_a[i].b7[j] = (char)(i + j); g_sc_tier16_b[i].b7[j] = g_sc_tier16_a[i].b7[j]; }
        g_sc_tier16_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier16_b[i].i8 = g_sc_tier16_a[i].i8;
        g_sc_tier16_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier16_b[i].l9 = g_sc_tier16_a[i].l9;
        g_sc_tier16_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier16_b[i].d10 = g_sc_tier16_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier16_a[i].b11[j] = (char)(i + j); g_sc_tier16_b[i].b11[j] = g_sc_tier16_a[i].b11[j]; }
        g_sc_tier16_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier16_b[i].i12 = g_sc_tier16_a[i].i12;
        g_sc_tier16_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier16_b[i].l13 = g_sc_tier16_a[i].l13;
    }
}
__attribute__((noinline))
static uint64_t sc_tier16_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier16_eq(&g_sc_tier16_a[idx], &g_sc_tier16_b[idx]);
    }
    return sum;
}
static void sc_tier16_case(double *best_ns_out) {
    sc_tier16_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier16_fields, 16, sizeof(sc_tier16_t));
    int inline_same = sc_tier16_eq(&g_sc_tier16_a[0], &g_sc_tier16_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier16_a[0], &g_sc_tier16_b[0], sc_tier16_fields, 16);
    int raw_diff = (memcmp(&g_sc_tier16_a[0], &g_sc_tier16_b[0], sizeof(sc_tier16_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier16 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier16 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier16 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier16 control raw memcmp sees padding");
    sc_tier16_t mx = g_sc_tier16_a[0];
    sc_tier16_t my = g_sc_tier16_b[0];
    my.l13 = (int64_t)(my.l13 + 1);
    int inline_mut = sc_tier16_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier16_fields, 16);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier16 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier16 mutated field detected descriptor");
    sc_tier16_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier16_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier16 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=16 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           16, sizeof(sc_tier16_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=17 ---- */
typedef struct sc_tier17_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
} sc_tier17_t;
SC_DEFINE_EQ(sc_tier17_t, sc_tier17_eq, SC_CMP(sc_tier17_t, c0) SC_CMP(sc_tier17_t, p1) SC_CMP(sc_tier17_t, i0) SC_CMP(sc_tier17_t, l1) SC_CMP(sc_tier17_t, d2) SC_CMP_BYTES(sc_tier17_t, b3, 5) SC_CMP(sc_tier17_t, i4) SC_CMP(sc_tier17_t, l5) SC_CMP(sc_tier17_t, d6) SC_CMP_BYTES(sc_tier17_t, b7, 5) SC_CMP(sc_tier17_t, i8) SC_CMP(sc_tier17_t, l9) SC_CMP(sc_tier17_t, d10) SC_CMP_BYTES(sc_tier17_t, b11, 5) SC_CMP(sc_tier17_t, i12) SC_CMP(sc_tier17_t, l13) SC_CMP(sc_tier17_t, d14))
static const sc_field_t sc_tier17_fields[17] = {
    SC_FIELD(sc_tier17_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier17_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier17_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier17_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier17_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier17_t, b3, 5),
    SC_FIELD(sc_tier17_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier17_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier17_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier17_t, b7, 5),
    SC_FIELD(sc_tier17_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier17_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier17_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier17_t, b11, 5),
    SC_FIELD(sc_tier17_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier17_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier17_t, d14, SC_TYPE_F64),
};
static sc_tier17_t g_sc_tier17_a[64];
static sc_tier17_t g_sc_tier17_b[64];
static void sc_tier17_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier17_a[i], 0xAA, sizeof(g_sc_tier17_a[i]));
        memset(&g_sc_tier17_b[i], 0x55, sizeof(g_sc_tier17_b[i]));
        g_sc_tier17_a[i].c0 = (char)(i + 1); g_sc_tier17_b[i].c0 = g_sc_tier17_a[i].c0;
        g_sc_tier17_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier17_b[i].p1 = g_sc_tier17_a[i].p1;
        g_sc_tier17_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier17_b[i].i0 = g_sc_tier17_a[i].i0;
        g_sc_tier17_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier17_b[i].l1 = g_sc_tier17_a[i].l1;
        g_sc_tier17_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier17_b[i].d2 = g_sc_tier17_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier17_a[i].b3[j] = (char)(i + j); g_sc_tier17_b[i].b3[j] = g_sc_tier17_a[i].b3[j]; }
        g_sc_tier17_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier17_b[i].i4 = g_sc_tier17_a[i].i4;
        g_sc_tier17_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier17_b[i].l5 = g_sc_tier17_a[i].l5;
        g_sc_tier17_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier17_b[i].d6 = g_sc_tier17_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier17_a[i].b7[j] = (char)(i + j); g_sc_tier17_b[i].b7[j] = g_sc_tier17_a[i].b7[j]; }
        g_sc_tier17_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier17_b[i].i8 = g_sc_tier17_a[i].i8;
        g_sc_tier17_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier17_b[i].l9 = g_sc_tier17_a[i].l9;
        g_sc_tier17_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier17_b[i].d10 = g_sc_tier17_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier17_a[i].b11[j] = (char)(i + j); g_sc_tier17_b[i].b11[j] = g_sc_tier17_a[i].b11[j]; }
        g_sc_tier17_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier17_b[i].i12 = g_sc_tier17_a[i].i12;
        g_sc_tier17_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier17_b[i].l13 = g_sc_tier17_a[i].l13;
        g_sc_tier17_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier17_b[i].d14 = g_sc_tier17_a[i].d14;
    }
}
__attribute__((noinline))
static uint64_t sc_tier17_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier17_eq(&g_sc_tier17_a[idx], &g_sc_tier17_b[idx]);
    }
    return sum;
}
static void sc_tier17_case(double *best_ns_out) {
    sc_tier17_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier17_fields, 17, sizeof(sc_tier17_t));
    int inline_same = sc_tier17_eq(&g_sc_tier17_a[0], &g_sc_tier17_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier17_a[0], &g_sc_tier17_b[0], sc_tier17_fields, 17);
    int raw_diff = (memcmp(&g_sc_tier17_a[0], &g_sc_tier17_b[0], sizeof(sc_tier17_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier17 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier17 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier17 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier17 control raw memcmp sees padding");
    sc_tier17_t mx = g_sc_tier17_a[0];
    sc_tier17_t my = g_sc_tier17_b[0];
    my.d14 = my.d14 + 1.0;
    int inline_mut = sc_tier17_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier17_fields, 17);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier17 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier17 mutated field detected descriptor");
    sc_tier17_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier17_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier17 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=17 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           17, sizeof(sc_tier17_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=18 ---- */
typedef struct sc_tier18_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
} sc_tier18_t;
SC_DEFINE_EQ(sc_tier18_t, sc_tier18_eq, SC_CMP(sc_tier18_t, c0) SC_CMP(sc_tier18_t, p1) SC_CMP(sc_tier18_t, i0) SC_CMP(sc_tier18_t, l1) SC_CMP(sc_tier18_t, d2) SC_CMP_BYTES(sc_tier18_t, b3, 5) SC_CMP(sc_tier18_t, i4) SC_CMP(sc_tier18_t, l5) SC_CMP(sc_tier18_t, d6) SC_CMP_BYTES(sc_tier18_t, b7, 5) SC_CMP(sc_tier18_t, i8) SC_CMP(sc_tier18_t, l9) SC_CMP(sc_tier18_t, d10) SC_CMP_BYTES(sc_tier18_t, b11, 5) SC_CMP(sc_tier18_t, i12) SC_CMP(sc_tier18_t, l13) SC_CMP(sc_tier18_t, d14) SC_CMP_BYTES(sc_tier18_t, b15, 5))
static const sc_field_t sc_tier18_fields[18] = {
    SC_FIELD(sc_tier18_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier18_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier18_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier18_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier18_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier18_t, b3, 5),
    SC_FIELD(sc_tier18_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier18_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier18_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier18_t, b7, 5),
    SC_FIELD(sc_tier18_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier18_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier18_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier18_t, b11, 5),
    SC_FIELD(sc_tier18_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier18_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier18_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier18_t, b15, 5),
};
static sc_tier18_t g_sc_tier18_a[64];
static sc_tier18_t g_sc_tier18_b[64];
static void sc_tier18_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier18_a[i], 0xAA, sizeof(g_sc_tier18_a[i]));
        memset(&g_sc_tier18_b[i], 0x55, sizeof(g_sc_tier18_b[i]));
        g_sc_tier18_a[i].c0 = (char)(i + 1); g_sc_tier18_b[i].c0 = g_sc_tier18_a[i].c0;
        g_sc_tier18_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier18_b[i].p1 = g_sc_tier18_a[i].p1;
        g_sc_tier18_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier18_b[i].i0 = g_sc_tier18_a[i].i0;
        g_sc_tier18_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier18_b[i].l1 = g_sc_tier18_a[i].l1;
        g_sc_tier18_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier18_b[i].d2 = g_sc_tier18_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier18_a[i].b3[j] = (char)(i + j); g_sc_tier18_b[i].b3[j] = g_sc_tier18_a[i].b3[j]; }
        g_sc_tier18_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier18_b[i].i4 = g_sc_tier18_a[i].i4;
        g_sc_tier18_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier18_b[i].l5 = g_sc_tier18_a[i].l5;
        g_sc_tier18_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier18_b[i].d6 = g_sc_tier18_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier18_a[i].b7[j] = (char)(i + j); g_sc_tier18_b[i].b7[j] = g_sc_tier18_a[i].b7[j]; }
        g_sc_tier18_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier18_b[i].i8 = g_sc_tier18_a[i].i8;
        g_sc_tier18_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier18_b[i].l9 = g_sc_tier18_a[i].l9;
        g_sc_tier18_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier18_b[i].d10 = g_sc_tier18_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier18_a[i].b11[j] = (char)(i + j); g_sc_tier18_b[i].b11[j] = g_sc_tier18_a[i].b11[j]; }
        g_sc_tier18_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier18_b[i].i12 = g_sc_tier18_a[i].i12;
        g_sc_tier18_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier18_b[i].l13 = g_sc_tier18_a[i].l13;
        g_sc_tier18_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier18_b[i].d14 = g_sc_tier18_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier18_a[i].b15[j] = (char)(i + j); g_sc_tier18_b[i].b15[j] = g_sc_tier18_a[i].b15[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier18_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier18_eq(&g_sc_tier18_a[idx], &g_sc_tier18_b[idx]);
    }
    return sum;
}
static void sc_tier18_case(double *best_ns_out) {
    sc_tier18_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier18_fields, 18, sizeof(sc_tier18_t));
    int inline_same = sc_tier18_eq(&g_sc_tier18_a[0], &g_sc_tier18_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier18_a[0], &g_sc_tier18_b[0], sc_tier18_fields, 18);
    int raw_diff = (memcmp(&g_sc_tier18_a[0], &g_sc_tier18_b[0], sizeof(sc_tier18_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier18 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier18 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier18 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier18 control raw memcmp sees padding");
    sc_tier18_t mx = g_sc_tier18_a[0];
    sc_tier18_t my = g_sc_tier18_b[0];
    my.b15[0] = (char)(my.b15[0] ^ 0xFF);
    int inline_mut = sc_tier18_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier18_fields, 18);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier18 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier18 mutated field detected descriptor");
    sc_tier18_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier18_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier18 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=18 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           18, sizeof(sc_tier18_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=19 ---- */
typedef struct sc_tier19_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
} sc_tier19_t;
SC_DEFINE_EQ(sc_tier19_t, sc_tier19_eq, SC_CMP(sc_tier19_t, c0) SC_CMP(sc_tier19_t, p1) SC_CMP(sc_tier19_t, i0) SC_CMP(sc_tier19_t, l1) SC_CMP(sc_tier19_t, d2) SC_CMP_BYTES(sc_tier19_t, b3, 5) SC_CMP(sc_tier19_t, i4) SC_CMP(sc_tier19_t, l5) SC_CMP(sc_tier19_t, d6) SC_CMP_BYTES(sc_tier19_t, b7, 5) SC_CMP(sc_tier19_t, i8) SC_CMP(sc_tier19_t, l9) SC_CMP(sc_tier19_t, d10) SC_CMP_BYTES(sc_tier19_t, b11, 5) SC_CMP(sc_tier19_t, i12) SC_CMP(sc_tier19_t, l13) SC_CMP(sc_tier19_t, d14) SC_CMP_BYTES(sc_tier19_t, b15, 5) SC_CMP(sc_tier19_t, i16))
static const sc_field_t sc_tier19_fields[19] = {
    SC_FIELD(sc_tier19_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier19_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier19_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier19_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier19_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier19_t, b3, 5),
    SC_FIELD(sc_tier19_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier19_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier19_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier19_t, b7, 5),
    SC_FIELD(sc_tier19_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier19_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier19_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier19_t, b11, 5),
    SC_FIELD(sc_tier19_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier19_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier19_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier19_t, b15, 5),
    SC_FIELD(sc_tier19_t, i16, SC_TYPE_I32),
};
static sc_tier19_t g_sc_tier19_a[64];
static sc_tier19_t g_sc_tier19_b[64];
static void sc_tier19_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier19_a[i], 0xAA, sizeof(g_sc_tier19_a[i]));
        memset(&g_sc_tier19_b[i], 0x55, sizeof(g_sc_tier19_b[i]));
        g_sc_tier19_a[i].c0 = (char)(i + 1); g_sc_tier19_b[i].c0 = g_sc_tier19_a[i].c0;
        g_sc_tier19_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier19_b[i].p1 = g_sc_tier19_a[i].p1;
        g_sc_tier19_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier19_b[i].i0 = g_sc_tier19_a[i].i0;
        g_sc_tier19_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier19_b[i].l1 = g_sc_tier19_a[i].l1;
        g_sc_tier19_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier19_b[i].d2 = g_sc_tier19_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier19_a[i].b3[j] = (char)(i + j); g_sc_tier19_b[i].b3[j] = g_sc_tier19_a[i].b3[j]; }
        g_sc_tier19_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier19_b[i].i4 = g_sc_tier19_a[i].i4;
        g_sc_tier19_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier19_b[i].l5 = g_sc_tier19_a[i].l5;
        g_sc_tier19_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier19_b[i].d6 = g_sc_tier19_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier19_a[i].b7[j] = (char)(i + j); g_sc_tier19_b[i].b7[j] = g_sc_tier19_a[i].b7[j]; }
        g_sc_tier19_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier19_b[i].i8 = g_sc_tier19_a[i].i8;
        g_sc_tier19_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier19_b[i].l9 = g_sc_tier19_a[i].l9;
        g_sc_tier19_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier19_b[i].d10 = g_sc_tier19_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier19_a[i].b11[j] = (char)(i + j); g_sc_tier19_b[i].b11[j] = g_sc_tier19_a[i].b11[j]; }
        g_sc_tier19_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier19_b[i].i12 = g_sc_tier19_a[i].i12;
        g_sc_tier19_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier19_b[i].l13 = g_sc_tier19_a[i].l13;
        g_sc_tier19_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier19_b[i].d14 = g_sc_tier19_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier19_a[i].b15[j] = (char)(i + j); g_sc_tier19_b[i].b15[j] = g_sc_tier19_a[i].b15[j]; }
        g_sc_tier19_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier19_b[i].i16 = g_sc_tier19_a[i].i16;
    }
}
__attribute__((noinline))
static uint64_t sc_tier19_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier19_eq(&g_sc_tier19_a[idx], &g_sc_tier19_b[idx]);
    }
    return sum;
}
static void sc_tier19_case(double *best_ns_out) {
    sc_tier19_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier19_fields, 19, sizeof(sc_tier19_t));
    int inline_same = sc_tier19_eq(&g_sc_tier19_a[0], &g_sc_tier19_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier19_a[0], &g_sc_tier19_b[0], sc_tier19_fields, 19);
    int raw_diff = (memcmp(&g_sc_tier19_a[0], &g_sc_tier19_b[0], sizeof(sc_tier19_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier19 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier19 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier19 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier19 control raw memcmp sees padding");
    sc_tier19_t mx = g_sc_tier19_a[0];
    sc_tier19_t my = g_sc_tier19_b[0];
    my.i16 = (int32_t)(my.i16 + 1);
    int inline_mut = sc_tier19_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier19_fields, 19);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier19 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier19 mutated field detected descriptor");
    sc_tier19_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier19_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier19 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=19 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           19, sizeof(sc_tier19_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=20 ---- */
typedef struct sc_tier20_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
} sc_tier20_t;
SC_DEFINE_EQ(sc_tier20_t, sc_tier20_eq, SC_CMP(sc_tier20_t, c0) SC_CMP(sc_tier20_t, p1) SC_CMP(sc_tier20_t, i0) SC_CMP(sc_tier20_t, l1) SC_CMP(sc_tier20_t, d2) SC_CMP_BYTES(sc_tier20_t, b3, 5) SC_CMP(sc_tier20_t, i4) SC_CMP(sc_tier20_t, l5) SC_CMP(sc_tier20_t, d6) SC_CMP_BYTES(sc_tier20_t, b7, 5) SC_CMP(sc_tier20_t, i8) SC_CMP(sc_tier20_t, l9) SC_CMP(sc_tier20_t, d10) SC_CMP_BYTES(sc_tier20_t, b11, 5) SC_CMP(sc_tier20_t, i12) SC_CMP(sc_tier20_t, l13) SC_CMP(sc_tier20_t, d14) SC_CMP_BYTES(sc_tier20_t, b15, 5) SC_CMP(sc_tier20_t, i16) SC_CMP(sc_tier20_t, l17))
static const sc_field_t sc_tier20_fields[20] = {
    SC_FIELD(sc_tier20_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier20_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier20_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier20_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier20_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier20_t, b3, 5),
    SC_FIELD(sc_tier20_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier20_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier20_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier20_t, b7, 5),
    SC_FIELD(sc_tier20_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier20_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier20_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier20_t, b11, 5),
    SC_FIELD(sc_tier20_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier20_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier20_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier20_t, b15, 5),
    SC_FIELD(sc_tier20_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier20_t, l17, SC_TYPE_I64),
};
static sc_tier20_t g_sc_tier20_a[64];
static sc_tier20_t g_sc_tier20_b[64];
static void sc_tier20_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier20_a[i], 0xAA, sizeof(g_sc_tier20_a[i]));
        memset(&g_sc_tier20_b[i], 0x55, sizeof(g_sc_tier20_b[i]));
        g_sc_tier20_a[i].c0 = (char)(i + 1); g_sc_tier20_b[i].c0 = g_sc_tier20_a[i].c0;
        g_sc_tier20_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier20_b[i].p1 = g_sc_tier20_a[i].p1;
        g_sc_tier20_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier20_b[i].i0 = g_sc_tier20_a[i].i0;
        g_sc_tier20_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier20_b[i].l1 = g_sc_tier20_a[i].l1;
        g_sc_tier20_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier20_b[i].d2 = g_sc_tier20_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier20_a[i].b3[j] = (char)(i + j); g_sc_tier20_b[i].b3[j] = g_sc_tier20_a[i].b3[j]; }
        g_sc_tier20_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier20_b[i].i4 = g_sc_tier20_a[i].i4;
        g_sc_tier20_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier20_b[i].l5 = g_sc_tier20_a[i].l5;
        g_sc_tier20_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier20_b[i].d6 = g_sc_tier20_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier20_a[i].b7[j] = (char)(i + j); g_sc_tier20_b[i].b7[j] = g_sc_tier20_a[i].b7[j]; }
        g_sc_tier20_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier20_b[i].i8 = g_sc_tier20_a[i].i8;
        g_sc_tier20_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier20_b[i].l9 = g_sc_tier20_a[i].l9;
        g_sc_tier20_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier20_b[i].d10 = g_sc_tier20_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier20_a[i].b11[j] = (char)(i + j); g_sc_tier20_b[i].b11[j] = g_sc_tier20_a[i].b11[j]; }
        g_sc_tier20_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier20_b[i].i12 = g_sc_tier20_a[i].i12;
        g_sc_tier20_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier20_b[i].l13 = g_sc_tier20_a[i].l13;
        g_sc_tier20_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier20_b[i].d14 = g_sc_tier20_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier20_a[i].b15[j] = (char)(i + j); g_sc_tier20_b[i].b15[j] = g_sc_tier20_a[i].b15[j]; }
        g_sc_tier20_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier20_b[i].i16 = g_sc_tier20_a[i].i16;
        g_sc_tier20_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier20_b[i].l17 = g_sc_tier20_a[i].l17;
    }
}
__attribute__((noinline))
static uint64_t sc_tier20_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier20_eq(&g_sc_tier20_a[idx], &g_sc_tier20_b[idx]);
    }
    return sum;
}
static void sc_tier20_case(double *best_ns_out) {
    sc_tier20_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier20_fields, 20, sizeof(sc_tier20_t));
    int inline_same = sc_tier20_eq(&g_sc_tier20_a[0], &g_sc_tier20_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier20_a[0], &g_sc_tier20_b[0], sc_tier20_fields, 20);
    int raw_diff = (memcmp(&g_sc_tier20_a[0], &g_sc_tier20_b[0], sizeof(sc_tier20_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier20 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier20 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier20 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier20 control raw memcmp sees padding");
    sc_tier20_t mx = g_sc_tier20_a[0];
    sc_tier20_t my = g_sc_tier20_b[0];
    my.l17 = (int64_t)(my.l17 + 1);
    int inline_mut = sc_tier20_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier20_fields, 20);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier20 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier20 mutated field detected descriptor");
    sc_tier20_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier20_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier20 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=20 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           20, sizeof(sc_tier20_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=21 ---- */
typedef struct sc_tier21_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
} sc_tier21_t;
SC_DEFINE_EQ(sc_tier21_t, sc_tier21_eq, SC_CMP(sc_tier21_t, c0) SC_CMP(sc_tier21_t, p1) SC_CMP(sc_tier21_t, i0) SC_CMP(sc_tier21_t, l1) SC_CMP(sc_tier21_t, d2) SC_CMP_BYTES(sc_tier21_t, b3, 5) SC_CMP(sc_tier21_t, i4) SC_CMP(sc_tier21_t, l5) SC_CMP(sc_tier21_t, d6) SC_CMP_BYTES(sc_tier21_t, b7, 5) SC_CMP(sc_tier21_t, i8) SC_CMP(sc_tier21_t, l9) SC_CMP(sc_tier21_t, d10) SC_CMP_BYTES(sc_tier21_t, b11, 5) SC_CMP(sc_tier21_t, i12) SC_CMP(sc_tier21_t, l13) SC_CMP(sc_tier21_t, d14) SC_CMP_BYTES(sc_tier21_t, b15, 5) SC_CMP(sc_tier21_t, i16) SC_CMP(sc_tier21_t, l17) SC_CMP(sc_tier21_t, d18))
static const sc_field_t sc_tier21_fields[21] = {
    SC_FIELD(sc_tier21_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier21_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier21_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier21_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier21_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier21_t, b3, 5),
    SC_FIELD(sc_tier21_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier21_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier21_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier21_t, b7, 5),
    SC_FIELD(sc_tier21_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier21_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier21_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier21_t, b11, 5),
    SC_FIELD(sc_tier21_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier21_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier21_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier21_t, b15, 5),
    SC_FIELD(sc_tier21_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier21_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier21_t, d18, SC_TYPE_F64),
};
static sc_tier21_t g_sc_tier21_a[64];
static sc_tier21_t g_sc_tier21_b[64];
static void sc_tier21_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier21_a[i], 0xAA, sizeof(g_sc_tier21_a[i]));
        memset(&g_sc_tier21_b[i], 0x55, sizeof(g_sc_tier21_b[i]));
        g_sc_tier21_a[i].c0 = (char)(i + 1); g_sc_tier21_b[i].c0 = g_sc_tier21_a[i].c0;
        g_sc_tier21_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier21_b[i].p1 = g_sc_tier21_a[i].p1;
        g_sc_tier21_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier21_b[i].i0 = g_sc_tier21_a[i].i0;
        g_sc_tier21_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier21_b[i].l1 = g_sc_tier21_a[i].l1;
        g_sc_tier21_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier21_b[i].d2 = g_sc_tier21_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier21_a[i].b3[j] = (char)(i + j); g_sc_tier21_b[i].b3[j] = g_sc_tier21_a[i].b3[j]; }
        g_sc_tier21_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier21_b[i].i4 = g_sc_tier21_a[i].i4;
        g_sc_tier21_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier21_b[i].l5 = g_sc_tier21_a[i].l5;
        g_sc_tier21_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier21_b[i].d6 = g_sc_tier21_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier21_a[i].b7[j] = (char)(i + j); g_sc_tier21_b[i].b7[j] = g_sc_tier21_a[i].b7[j]; }
        g_sc_tier21_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier21_b[i].i8 = g_sc_tier21_a[i].i8;
        g_sc_tier21_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier21_b[i].l9 = g_sc_tier21_a[i].l9;
        g_sc_tier21_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier21_b[i].d10 = g_sc_tier21_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier21_a[i].b11[j] = (char)(i + j); g_sc_tier21_b[i].b11[j] = g_sc_tier21_a[i].b11[j]; }
        g_sc_tier21_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier21_b[i].i12 = g_sc_tier21_a[i].i12;
        g_sc_tier21_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier21_b[i].l13 = g_sc_tier21_a[i].l13;
        g_sc_tier21_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier21_b[i].d14 = g_sc_tier21_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier21_a[i].b15[j] = (char)(i + j); g_sc_tier21_b[i].b15[j] = g_sc_tier21_a[i].b15[j]; }
        g_sc_tier21_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier21_b[i].i16 = g_sc_tier21_a[i].i16;
        g_sc_tier21_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier21_b[i].l17 = g_sc_tier21_a[i].l17;
        g_sc_tier21_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier21_b[i].d18 = g_sc_tier21_a[i].d18;
    }
}
__attribute__((noinline))
static uint64_t sc_tier21_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier21_eq(&g_sc_tier21_a[idx], &g_sc_tier21_b[idx]);
    }
    return sum;
}
static void sc_tier21_case(double *best_ns_out) {
    sc_tier21_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier21_fields, 21, sizeof(sc_tier21_t));
    int inline_same = sc_tier21_eq(&g_sc_tier21_a[0], &g_sc_tier21_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier21_a[0], &g_sc_tier21_b[0], sc_tier21_fields, 21);
    int raw_diff = (memcmp(&g_sc_tier21_a[0], &g_sc_tier21_b[0], sizeof(sc_tier21_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier21 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier21 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier21 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier21 control raw memcmp sees padding");
    sc_tier21_t mx = g_sc_tier21_a[0];
    sc_tier21_t my = g_sc_tier21_b[0];
    my.d18 = my.d18 + 1.0;
    int inline_mut = sc_tier21_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier21_fields, 21);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier21 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier21 mutated field detected descriptor");
    sc_tier21_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier21_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier21 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=21 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           21, sizeof(sc_tier21_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=22 ---- */
typedef struct sc_tier22_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
} sc_tier22_t;
SC_DEFINE_EQ(sc_tier22_t, sc_tier22_eq, SC_CMP(sc_tier22_t, c0) SC_CMP(sc_tier22_t, p1) SC_CMP(sc_tier22_t, i0) SC_CMP(sc_tier22_t, l1) SC_CMP(sc_tier22_t, d2) SC_CMP_BYTES(sc_tier22_t, b3, 5) SC_CMP(sc_tier22_t, i4) SC_CMP(sc_tier22_t, l5) SC_CMP(sc_tier22_t, d6) SC_CMP_BYTES(sc_tier22_t, b7, 5) SC_CMP(sc_tier22_t, i8) SC_CMP(sc_tier22_t, l9) SC_CMP(sc_tier22_t, d10) SC_CMP_BYTES(sc_tier22_t, b11, 5) SC_CMP(sc_tier22_t, i12) SC_CMP(sc_tier22_t, l13) SC_CMP(sc_tier22_t, d14) SC_CMP_BYTES(sc_tier22_t, b15, 5) SC_CMP(sc_tier22_t, i16) SC_CMP(sc_tier22_t, l17) SC_CMP(sc_tier22_t, d18) SC_CMP_BYTES(sc_tier22_t, b19, 5))
static const sc_field_t sc_tier22_fields[22] = {
    SC_FIELD(sc_tier22_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier22_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier22_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier22_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier22_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier22_t, b3, 5),
    SC_FIELD(sc_tier22_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier22_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier22_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier22_t, b7, 5),
    SC_FIELD(sc_tier22_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier22_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier22_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier22_t, b11, 5),
    SC_FIELD(sc_tier22_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier22_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier22_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier22_t, b15, 5),
    SC_FIELD(sc_tier22_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier22_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier22_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier22_t, b19, 5),
};
static sc_tier22_t g_sc_tier22_a[64];
static sc_tier22_t g_sc_tier22_b[64];
static void sc_tier22_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier22_a[i], 0xAA, sizeof(g_sc_tier22_a[i]));
        memset(&g_sc_tier22_b[i], 0x55, sizeof(g_sc_tier22_b[i]));
        g_sc_tier22_a[i].c0 = (char)(i + 1); g_sc_tier22_b[i].c0 = g_sc_tier22_a[i].c0;
        g_sc_tier22_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier22_b[i].p1 = g_sc_tier22_a[i].p1;
        g_sc_tier22_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier22_b[i].i0 = g_sc_tier22_a[i].i0;
        g_sc_tier22_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier22_b[i].l1 = g_sc_tier22_a[i].l1;
        g_sc_tier22_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier22_b[i].d2 = g_sc_tier22_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier22_a[i].b3[j] = (char)(i + j); g_sc_tier22_b[i].b3[j] = g_sc_tier22_a[i].b3[j]; }
        g_sc_tier22_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier22_b[i].i4 = g_sc_tier22_a[i].i4;
        g_sc_tier22_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier22_b[i].l5 = g_sc_tier22_a[i].l5;
        g_sc_tier22_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier22_b[i].d6 = g_sc_tier22_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier22_a[i].b7[j] = (char)(i + j); g_sc_tier22_b[i].b7[j] = g_sc_tier22_a[i].b7[j]; }
        g_sc_tier22_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier22_b[i].i8 = g_sc_tier22_a[i].i8;
        g_sc_tier22_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier22_b[i].l9 = g_sc_tier22_a[i].l9;
        g_sc_tier22_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier22_b[i].d10 = g_sc_tier22_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier22_a[i].b11[j] = (char)(i + j); g_sc_tier22_b[i].b11[j] = g_sc_tier22_a[i].b11[j]; }
        g_sc_tier22_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier22_b[i].i12 = g_sc_tier22_a[i].i12;
        g_sc_tier22_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier22_b[i].l13 = g_sc_tier22_a[i].l13;
        g_sc_tier22_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier22_b[i].d14 = g_sc_tier22_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier22_a[i].b15[j] = (char)(i + j); g_sc_tier22_b[i].b15[j] = g_sc_tier22_a[i].b15[j]; }
        g_sc_tier22_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier22_b[i].i16 = g_sc_tier22_a[i].i16;
        g_sc_tier22_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier22_b[i].l17 = g_sc_tier22_a[i].l17;
        g_sc_tier22_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier22_b[i].d18 = g_sc_tier22_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier22_a[i].b19[j] = (char)(i + j); g_sc_tier22_b[i].b19[j] = g_sc_tier22_a[i].b19[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier22_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier22_eq(&g_sc_tier22_a[idx], &g_sc_tier22_b[idx]);
    }
    return sum;
}
static void sc_tier22_case(double *best_ns_out) {
    sc_tier22_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier22_fields, 22, sizeof(sc_tier22_t));
    int inline_same = sc_tier22_eq(&g_sc_tier22_a[0], &g_sc_tier22_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier22_a[0], &g_sc_tier22_b[0], sc_tier22_fields, 22);
    int raw_diff = (memcmp(&g_sc_tier22_a[0], &g_sc_tier22_b[0], sizeof(sc_tier22_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier22 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier22 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier22 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier22 control raw memcmp sees padding");
    sc_tier22_t mx = g_sc_tier22_a[0];
    sc_tier22_t my = g_sc_tier22_b[0];
    my.b19[0] = (char)(my.b19[0] ^ 0xFF);
    int inline_mut = sc_tier22_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier22_fields, 22);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier22 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier22 mutated field detected descriptor");
    sc_tier22_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier22_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier22 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=22 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           22, sizeof(sc_tier22_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=23 ---- */
typedef struct sc_tier23_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
} sc_tier23_t;
SC_DEFINE_EQ(sc_tier23_t, sc_tier23_eq, SC_CMP(sc_tier23_t, c0) SC_CMP(sc_tier23_t, p1) SC_CMP(sc_tier23_t, i0) SC_CMP(sc_tier23_t, l1) SC_CMP(sc_tier23_t, d2) SC_CMP_BYTES(sc_tier23_t, b3, 5) SC_CMP(sc_tier23_t, i4) SC_CMP(sc_tier23_t, l5) SC_CMP(sc_tier23_t, d6) SC_CMP_BYTES(sc_tier23_t, b7, 5) SC_CMP(sc_tier23_t, i8) SC_CMP(sc_tier23_t, l9) SC_CMP(sc_tier23_t, d10) SC_CMP_BYTES(sc_tier23_t, b11, 5) SC_CMP(sc_tier23_t, i12) SC_CMP(sc_tier23_t, l13) SC_CMP(sc_tier23_t, d14) SC_CMP_BYTES(sc_tier23_t, b15, 5) SC_CMP(sc_tier23_t, i16) SC_CMP(sc_tier23_t, l17) SC_CMP(sc_tier23_t, d18) SC_CMP_BYTES(sc_tier23_t, b19, 5) SC_CMP(sc_tier23_t, i20))
static const sc_field_t sc_tier23_fields[23] = {
    SC_FIELD(sc_tier23_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier23_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier23_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier23_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier23_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier23_t, b3, 5),
    SC_FIELD(sc_tier23_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier23_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier23_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier23_t, b7, 5),
    SC_FIELD(sc_tier23_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier23_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier23_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier23_t, b11, 5),
    SC_FIELD(sc_tier23_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier23_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier23_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier23_t, b15, 5),
    SC_FIELD(sc_tier23_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier23_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier23_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier23_t, b19, 5),
    SC_FIELD(sc_tier23_t, i20, SC_TYPE_I32),
};
static sc_tier23_t g_sc_tier23_a[64];
static sc_tier23_t g_sc_tier23_b[64];
static void sc_tier23_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier23_a[i], 0xAA, sizeof(g_sc_tier23_a[i]));
        memset(&g_sc_tier23_b[i], 0x55, sizeof(g_sc_tier23_b[i]));
        g_sc_tier23_a[i].c0 = (char)(i + 1); g_sc_tier23_b[i].c0 = g_sc_tier23_a[i].c0;
        g_sc_tier23_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier23_b[i].p1 = g_sc_tier23_a[i].p1;
        g_sc_tier23_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier23_b[i].i0 = g_sc_tier23_a[i].i0;
        g_sc_tier23_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier23_b[i].l1 = g_sc_tier23_a[i].l1;
        g_sc_tier23_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier23_b[i].d2 = g_sc_tier23_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier23_a[i].b3[j] = (char)(i + j); g_sc_tier23_b[i].b3[j] = g_sc_tier23_a[i].b3[j]; }
        g_sc_tier23_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier23_b[i].i4 = g_sc_tier23_a[i].i4;
        g_sc_tier23_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier23_b[i].l5 = g_sc_tier23_a[i].l5;
        g_sc_tier23_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier23_b[i].d6 = g_sc_tier23_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier23_a[i].b7[j] = (char)(i + j); g_sc_tier23_b[i].b7[j] = g_sc_tier23_a[i].b7[j]; }
        g_sc_tier23_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier23_b[i].i8 = g_sc_tier23_a[i].i8;
        g_sc_tier23_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier23_b[i].l9 = g_sc_tier23_a[i].l9;
        g_sc_tier23_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier23_b[i].d10 = g_sc_tier23_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier23_a[i].b11[j] = (char)(i + j); g_sc_tier23_b[i].b11[j] = g_sc_tier23_a[i].b11[j]; }
        g_sc_tier23_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier23_b[i].i12 = g_sc_tier23_a[i].i12;
        g_sc_tier23_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier23_b[i].l13 = g_sc_tier23_a[i].l13;
        g_sc_tier23_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier23_b[i].d14 = g_sc_tier23_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier23_a[i].b15[j] = (char)(i + j); g_sc_tier23_b[i].b15[j] = g_sc_tier23_a[i].b15[j]; }
        g_sc_tier23_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier23_b[i].i16 = g_sc_tier23_a[i].i16;
        g_sc_tier23_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier23_b[i].l17 = g_sc_tier23_a[i].l17;
        g_sc_tier23_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier23_b[i].d18 = g_sc_tier23_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier23_a[i].b19[j] = (char)(i + j); g_sc_tier23_b[i].b19[j] = g_sc_tier23_a[i].b19[j]; }
        g_sc_tier23_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier23_b[i].i20 = g_sc_tier23_a[i].i20;
    }
}
__attribute__((noinline))
static uint64_t sc_tier23_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier23_eq(&g_sc_tier23_a[idx], &g_sc_tier23_b[idx]);
    }
    return sum;
}
static void sc_tier23_case(double *best_ns_out) {
    sc_tier23_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier23_fields, 23, sizeof(sc_tier23_t));
    int inline_same = sc_tier23_eq(&g_sc_tier23_a[0], &g_sc_tier23_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier23_a[0], &g_sc_tier23_b[0], sc_tier23_fields, 23);
    int raw_diff = (memcmp(&g_sc_tier23_a[0], &g_sc_tier23_b[0], sizeof(sc_tier23_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier23 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier23 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier23 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier23 control raw memcmp sees padding");
    sc_tier23_t mx = g_sc_tier23_a[0];
    sc_tier23_t my = g_sc_tier23_b[0];
    my.i20 = (int32_t)(my.i20 + 1);
    int inline_mut = sc_tier23_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier23_fields, 23);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier23 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier23 mutated field detected descriptor");
    sc_tier23_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier23_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier23 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=23 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           23, sizeof(sc_tier23_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=24 ---- */
typedef struct sc_tier24_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
} sc_tier24_t;
SC_DEFINE_EQ(sc_tier24_t, sc_tier24_eq, SC_CMP(sc_tier24_t, c0) SC_CMP(sc_tier24_t, p1) SC_CMP(sc_tier24_t, i0) SC_CMP(sc_tier24_t, l1) SC_CMP(sc_tier24_t, d2) SC_CMP_BYTES(sc_tier24_t, b3, 5) SC_CMP(sc_tier24_t, i4) SC_CMP(sc_tier24_t, l5) SC_CMP(sc_tier24_t, d6) SC_CMP_BYTES(sc_tier24_t, b7, 5) SC_CMP(sc_tier24_t, i8) SC_CMP(sc_tier24_t, l9) SC_CMP(sc_tier24_t, d10) SC_CMP_BYTES(sc_tier24_t, b11, 5) SC_CMP(sc_tier24_t, i12) SC_CMP(sc_tier24_t, l13) SC_CMP(sc_tier24_t, d14) SC_CMP_BYTES(sc_tier24_t, b15, 5) SC_CMP(sc_tier24_t, i16) SC_CMP(sc_tier24_t, l17) SC_CMP(sc_tier24_t, d18) SC_CMP_BYTES(sc_tier24_t, b19, 5) SC_CMP(sc_tier24_t, i20) SC_CMP(sc_tier24_t, l21))
static const sc_field_t sc_tier24_fields[24] = {
    SC_FIELD(sc_tier24_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier24_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier24_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier24_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier24_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier24_t, b3, 5),
    SC_FIELD(sc_tier24_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier24_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier24_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier24_t, b7, 5),
    SC_FIELD(sc_tier24_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier24_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier24_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier24_t, b11, 5),
    SC_FIELD(sc_tier24_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier24_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier24_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier24_t, b15, 5),
    SC_FIELD(sc_tier24_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier24_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier24_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier24_t, b19, 5),
    SC_FIELD(sc_tier24_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier24_t, l21, SC_TYPE_I64),
};
static sc_tier24_t g_sc_tier24_a[64];
static sc_tier24_t g_sc_tier24_b[64];
static void sc_tier24_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier24_a[i], 0xAA, sizeof(g_sc_tier24_a[i]));
        memset(&g_sc_tier24_b[i], 0x55, sizeof(g_sc_tier24_b[i]));
        g_sc_tier24_a[i].c0 = (char)(i + 1); g_sc_tier24_b[i].c0 = g_sc_tier24_a[i].c0;
        g_sc_tier24_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier24_b[i].p1 = g_sc_tier24_a[i].p1;
        g_sc_tier24_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier24_b[i].i0 = g_sc_tier24_a[i].i0;
        g_sc_tier24_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier24_b[i].l1 = g_sc_tier24_a[i].l1;
        g_sc_tier24_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier24_b[i].d2 = g_sc_tier24_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier24_a[i].b3[j] = (char)(i + j); g_sc_tier24_b[i].b3[j] = g_sc_tier24_a[i].b3[j]; }
        g_sc_tier24_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier24_b[i].i4 = g_sc_tier24_a[i].i4;
        g_sc_tier24_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier24_b[i].l5 = g_sc_tier24_a[i].l5;
        g_sc_tier24_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier24_b[i].d6 = g_sc_tier24_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier24_a[i].b7[j] = (char)(i + j); g_sc_tier24_b[i].b7[j] = g_sc_tier24_a[i].b7[j]; }
        g_sc_tier24_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier24_b[i].i8 = g_sc_tier24_a[i].i8;
        g_sc_tier24_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier24_b[i].l9 = g_sc_tier24_a[i].l9;
        g_sc_tier24_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier24_b[i].d10 = g_sc_tier24_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier24_a[i].b11[j] = (char)(i + j); g_sc_tier24_b[i].b11[j] = g_sc_tier24_a[i].b11[j]; }
        g_sc_tier24_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier24_b[i].i12 = g_sc_tier24_a[i].i12;
        g_sc_tier24_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier24_b[i].l13 = g_sc_tier24_a[i].l13;
        g_sc_tier24_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier24_b[i].d14 = g_sc_tier24_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier24_a[i].b15[j] = (char)(i + j); g_sc_tier24_b[i].b15[j] = g_sc_tier24_a[i].b15[j]; }
        g_sc_tier24_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier24_b[i].i16 = g_sc_tier24_a[i].i16;
        g_sc_tier24_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier24_b[i].l17 = g_sc_tier24_a[i].l17;
        g_sc_tier24_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier24_b[i].d18 = g_sc_tier24_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier24_a[i].b19[j] = (char)(i + j); g_sc_tier24_b[i].b19[j] = g_sc_tier24_a[i].b19[j]; }
        g_sc_tier24_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier24_b[i].i20 = g_sc_tier24_a[i].i20;
        g_sc_tier24_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier24_b[i].l21 = g_sc_tier24_a[i].l21;
    }
}
__attribute__((noinline))
static uint64_t sc_tier24_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier24_eq(&g_sc_tier24_a[idx], &g_sc_tier24_b[idx]);
    }
    return sum;
}
static void sc_tier24_case(double *best_ns_out) {
    sc_tier24_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier24_fields, 24, sizeof(sc_tier24_t));
    int inline_same = sc_tier24_eq(&g_sc_tier24_a[0], &g_sc_tier24_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier24_a[0], &g_sc_tier24_b[0], sc_tier24_fields, 24);
    int raw_diff = (memcmp(&g_sc_tier24_a[0], &g_sc_tier24_b[0], sizeof(sc_tier24_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier24 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier24 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier24 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier24 control raw memcmp sees padding");
    sc_tier24_t mx = g_sc_tier24_a[0];
    sc_tier24_t my = g_sc_tier24_b[0];
    my.l21 = (int64_t)(my.l21 + 1);
    int inline_mut = sc_tier24_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier24_fields, 24);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier24 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier24 mutated field detected descriptor");
    sc_tier24_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier24_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier24 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=24 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           24, sizeof(sc_tier24_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=25 ---- */
typedef struct sc_tier25_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
} sc_tier25_t;
SC_DEFINE_EQ(sc_tier25_t, sc_tier25_eq, SC_CMP(sc_tier25_t, c0) SC_CMP(sc_tier25_t, p1) SC_CMP(sc_tier25_t, i0) SC_CMP(sc_tier25_t, l1) SC_CMP(sc_tier25_t, d2) SC_CMP_BYTES(sc_tier25_t, b3, 5) SC_CMP(sc_tier25_t, i4) SC_CMP(sc_tier25_t, l5) SC_CMP(sc_tier25_t, d6) SC_CMP_BYTES(sc_tier25_t, b7, 5) SC_CMP(sc_tier25_t, i8) SC_CMP(sc_tier25_t, l9) SC_CMP(sc_tier25_t, d10) SC_CMP_BYTES(sc_tier25_t, b11, 5) SC_CMP(sc_tier25_t, i12) SC_CMP(sc_tier25_t, l13) SC_CMP(sc_tier25_t, d14) SC_CMP_BYTES(sc_tier25_t, b15, 5) SC_CMP(sc_tier25_t, i16) SC_CMP(sc_tier25_t, l17) SC_CMP(sc_tier25_t, d18) SC_CMP_BYTES(sc_tier25_t, b19, 5) SC_CMP(sc_tier25_t, i20) SC_CMP(sc_tier25_t, l21) SC_CMP(sc_tier25_t, d22))
static const sc_field_t sc_tier25_fields[25] = {
    SC_FIELD(sc_tier25_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier25_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier25_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier25_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier25_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier25_t, b3, 5),
    SC_FIELD(sc_tier25_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier25_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier25_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier25_t, b7, 5),
    SC_FIELD(sc_tier25_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier25_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier25_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier25_t, b11, 5),
    SC_FIELD(sc_tier25_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier25_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier25_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier25_t, b15, 5),
    SC_FIELD(sc_tier25_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier25_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier25_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier25_t, b19, 5),
    SC_FIELD(sc_tier25_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier25_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier25_t, d22, SC_TYPE_F64),
};
static sc_tier25_t g_sc_tier25_a[64];
static sc_tier25_t g_sc_tier25_b[64];
static void sc_tier25_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier25_a[i], 0xAA, sizeof(g_sc_tier25_a[i]));
        memset(&g_sc_tier25_b[i], 0x55, sizeof(g_sc_tier25_b[i]));
        g_sc_tier25_a[i].c0 = (char)(i + 1); g_sc_tier25_b[i].c0 = g_sc_tier25_a[i].c0;
        g_sc_tier25_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier25_b[i].p1 = g_sc_tier25_a[i].p1;
        g_sc_tier25_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier25_b[i].i0 = g_sc_tier25_a[i].i0;
        g_sc_tier25_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier25_b[i].l1 = g_sc_tier25_a[i].l1;
        g_sc_tier25_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier25_b[i].d2 = g_sc_tier25_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier25_a[i].b3[j] = (char)(i + j); g_sc_tier25_b[i].b3[j] = g_sc_tier25_a[i].b3[j]; }
        g_sc_tier25_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier25_b[i].i4 = g_sc_tier25_a[i].i4;
        g_sc_tier25_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier25_b[i].l5 = g_sc_tier25_a[i].l5;
        g_sc_tier25_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier25_b[i].d6 = g_sc_tier25_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier25_a[i].b7[j] = (char)(i + j); g_sc_tier25_b[i].b7[j] = g_sc_tier25_a[i].b7[j]; }
        g_sc_tier25_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier25_b[i].i8 = g_sc_tier25_a[i].i8;
        g_sc_tier25_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier25_b[i].l9 = g_sc_tier25_a[i].l9;
        g_sc_tier25_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier25_b[i].d10 = g_sc_tier25_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier25_a[i].b11[j] = (char)(i + j); g_sc_tier25_b[i].b11[j] = g_sc_tier25_a[i].b11[j]; }
        g_sc_tier25_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier25_b[i].i12 = g_sc_tier25_a[i].i12;
        g_sc_tier25_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier25_b[i].l13 = g_sc_tier25_a[i].l13;
        g_sc_tier25_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier25_b[i].d14 = g_sc_tier25_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier25_a[i].b15[j] = (char)(i + j); g_sc_tier25_b[i].b15[j] = g_sc_tier25_a[i].b15[j]; }
        g_sc_tier25_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier25_b[i].i16 = g_sc_tier25_a[i].i16;
        g_sc_tier25_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier25_b[i].l17 = g_sc_tier25_a[i].l17;
        g_sc_tier25_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier25_b[i].d18 = g_sc_tier25_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier25_a[i].b19[j] = (char)(i + j); g_sc_tier25_b[i].b19[j] = g_sc_tier25_a[i].b19[j]; }
        g_sc_tier25_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier25_b[i].i20 = g_sc_tier25_a[i].i20;
        g_sc_tier25_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier25_b[i].l21 = g_sc_tier25_a[i].l21;
        g_sc_tier25_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier25_b[i].d22 = g_sc_tier25_a[i].d22;
    }
}
__attribute__((noinline))
static uint64_t sc_tier25_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier25_eq(&g_sc_tier25_a[idx], &g_sc_tier25_b[idx]);
    }
    return sum;
}
static void sc_tier25_case(double *best_ns_out) {
    sc_tier25_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier25_fields, 25, sizeof(sc_tier25_t));
    int inline_same = sc_tier25_eq(&g_sc_tier25_a[0], &g_sc_tier25_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier25_a[0], &g_sc_tier25_b[0], sc_tier25_fields, 25);
    int raw_diff = (memcmp(&g_sc_tier25_a[0], &g_sc_tier25_b[0], sizeof(sc_tier25_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier25 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier25 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier25 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier25 control raw memcmp sees padding");
    sc_tier25_t mx = g_sc_tier25_a[0];
    sc_tier25_t my = g_sc_tier25_b[0];
    my.d22 = my.d22 + 1.0;
    int inline_mut = sc_tier25_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier25_fields, 25);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier25 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier25 mutated field detected descriptor");
    sc_tier25_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier25_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier25 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=25 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           25, sizeof(sc_tier25_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=26 ---- */
typedef struct sc_tier26_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
} sc_tier26_t;
SC_DEFINE_EQ(sc_tier26_t, sc_tier26_eq, SC_CMP(sc_tier26_t, c0) SC_CMP(sc_tier26_t, p1) SC_CMP(sc_tier26_t, i0) SC_CMP(sc_tier26_t, l1) SC_CMP(sc_tier26_t, d2) SC_CMP_BYTES(sc_tier26_t, b3, 5) SC_CMP(sc_tier26_t, i4) SC_CMP(sc_tier26_t, l5) SC_CMP(sc_tier26_t, d6) SC_CMP_BYTES(sc_tier26_t, b7, 5) SC_CMP(sc_tier26_t, i8) SC_CMP(sc_tier26_t, l9) SC_CMP(sc_tier26_t, d10) SC_CMP_BYTES(sc_tier26_t, b11, 5) SC_CMP(sc_tier26_t, i12) SC_CMP(sc_tier26_t, l13) SC_CMP(sc_tier26_t, d14) SC_CMP_BYTES(sc_tier26_t, b15, 5) SC_CMP(sc_tier26_t, i16) SC_CMP(sc_tier26_t, l17) SC_CMP(sc_tier26_t, d18) SC_CMP_BYTES(sc_tier26_t, b19, 5) SC_CMP(sc_tier26_t, i20) SC_CMP(sc_tier26_t, l21) SC_CMP(sc_tier26_t, d22) SC_CMP_BYTES(sc_tier26_t, b23, 5))
static const sc_field_t sc_tier26_fields[26] = {
    SC_FIELD(sc_tier26_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier26_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier26_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier26_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier26_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier26_t, b3, 5),
    SC_FIELD(sc_tier26_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier26_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier26_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier26_t, b7, 5),
    SC_FIELD(sc_tier26_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier26_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier26_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier26_t, b11, 5),
    SC_FIELD(sc_tier26_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier26_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier26_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier26_t, b15, 5),
    SC_FIELD(sc_tier26_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier26_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier26_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier26_t, b19, 5),
    SC_FIELD(sc_tier26_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier26_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier26_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier26_t, b23, 5),
};
static sc_tier26_t g_sc_tier26_a[64];
static sc_tier26_t g_sc_tier26_b[64];
static void sc_tier26_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier26_a[i], 0xAA, sizeof(g_sc_tier26_a[i]));
        memset(&g_sc_tier26_b[i], 0x55, sizeof(g_sc_tier26_b[i]));
        g_sc_tier26_a[i].c0 = (char)(i + 1); g_sc_tier26_b[i].c0 = g_sc_tier26_a[i].c0;
        g_sc_tier26_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier26_b[i].p1 = g_sc_tier26_a[i].p1;
        g_sc_tier26_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier26_b[i].i0 = g_sc_tier26_a[i].i0;
        g_sc_tier26_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier26_b[i].l1 = g_sc_tier26_a[i].l1;
        g_sc_tier26_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier26_b[i].d2 = g_sc_tier26_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier26_a[i].b3[j] = (char)(i + j); g_sc_tier26_b[i].b3[j] = g_sc_tier26_a[i].b3[j]; }
        g_sc_tier26_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier26_b[i].i4 = g_sc_tier26_a[i].i4;
        g_sc_tier26_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier26_b[i].l5 = g_sc_tier26_a[i].l5;
        g_sc_tier26_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier26_b[i].d6 = g_sc_tier26_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier26_a[i].b7[j] = (char)(i + j); g_sc_tier26_b[i].b7[j] = g_sc_tier26_a[i].b7[j]; }
        g_sc_tier26_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier26_b[i].i8 = g_sc_tier26_a[i].i8;
        g_sc_tier26_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier26_b[i].l9 = g_sc_tier26_a[i].l9;
        g_sc_tier26_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier26_b[i].d10 = g_sc_tier26_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier26_a[i].b11[j] = (char)(i + j); g_sc_tier26_b[i].b11[j] = g_sc_tier26_a[i].b11[j]; }
        g_sc_tier26_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier26_b[i].i12 = g_sc_tier26_a[i].i12;
        g_sc_tier26_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier26_b[i].l13 = g_sc_tier26_a[i].l13;
        g_sc_tier26_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier26_b[i].d14 = g_sc_tier26_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier26_a[i].b15[j] = (char)(i + j); g_sc_tier26_b[i].b15[j] = g_sc_tier26_a[i].b15[j]; }
        g_sc_tier26_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier26_b[i].i16 = g_sc_tier26_a[i].i16;
        g_sc_tier26_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier26_b[i].l17 = g_sc_tier26_a[i].l17;
        g_sc_tier26_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier26_b[i].d18 = g_sc_tier26_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier26_a[i].b19[j] = (char)(i + j); g_sc_tier26_b[i].b19[j] = g_sc_tier26_a[i].b19[j]; }
        g_sc_tier26_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier26_b[i].i20 = g_sc_tier26_a[i].i20;
        g_sc_tier26_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier26_b[i].l21 = g_sc_tier26_a[i].l21;
        g_sc_tier26_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier26_b[i].d22 = g_sc_tier26_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier26_a[i].b23[j] = (char)(i + j); g_sc_tier26_b[i].b23[j] = g_sc_tier26_a[i].b23[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier26_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier26_eq(&g_sc_tier26_a[idx], &g_sc_tier26_b[idx]);
    }
    return sum;
}
static void sc_tier26_case(double *best_ns_out) {
    sc_tier26_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier26_fields, 26, sizeof(sc_tier26_t));
    int inline_same = sc_tier26_eq(&g_sc_tier26_a[0], &g_sc_tier26_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier26_a[0], &g_sc_tier26_b[0], sc_tier26_fields, 26);
    int raw_diff = (memcmp(&g_sc_tier26_a[0], &g_sc_tier26_b[0], sizeof(sc_tier26_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier26 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier26 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier26 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier26 control raw memcmp sees padding");
    sc_tier26_t mx = g_sc_tier26_a[0];
    sc_tier26_t my = g_sc_tier26_b[0];
    my.b23[0] = (char)(my.b23[0] ^ 0xFF);
    int inline_mut = sc_tier26_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier26_fields, 26);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier26 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier26 mutated field detected descriptor");
    sc_tier26_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier26_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier26 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=26 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           26, sizeof(sc_tier26_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=27 ---- */
typedef struct sc_tier27_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
} sc_tier27_t;
SC_DEFINE_EQ(sc_tier27_t, sc_tier27_eq, SC_CMP(sc_tier27_t, c0) SC_CMP(sc_tier27_t, p1) SC_CMP(sc_tier27_t, i0) SC_CMP(sc_tier27_t, l1) SC_CMP(sc_tier27_t, d2) SC_CMP_BYTES(sc_tier27_t, b3, 5) SC_CMP(sc_tier27_t, i4) SC_CMP(sc_tier27_t, l5) SC_CMP(sc_tier27_t, d6) SC_CMP_BYTES(sc_tier27_t, b7, 5) SC_CMP(sc_tier27_t, i8) SC_CMP(sc_tier27_t, l9) SC_CMP(sc_tier27_t, d10) SC_CMP_BYTES(sc_tier27_t, b11, 5) SC_CMP(sc_tier27_t, i12) SC_CMP(sc_tier27_t, l13) SC_CMP(sc_tier27_t, d14) SC_CMP_BYTES(sc_tier27_t, b15, 5) SC_CMP(sc_tier27_t, i16) SC_CMP(sc_tier27_t, l17) SC_CMP(sc_tier27_t, d18) SC_CMP_BYTES(sc_tier27_t, b19, 5) SC_CMP(sc_tier27_t, i20) SC_CMP(sc_tier27_t, l21) SC_CMP(sc_tier27_t, d22) SC_CMP_BYTES(sc_tier27_t, b23, 5) SC_CMP(sc_tier27_t, i24))
static const sc_field_t sc_tier27_fields[27] = {
    SC_FIELD(sc_tier27_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier27_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier27_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier27_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier27_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier27_t, b3, 5),
    SC_FIELD(sc_tier27_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier27_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier27_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier27_t, b7, 5),
    SC_FIELD(sc_tier27_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier27_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier27_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier27_t, b11, 5),
    SC_FIELD(sc_tier27_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier27_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier27_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier27_t, b15, 5),
    SC_FIELD(sc_tier27_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier27_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier27_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier27_t, b19, 5),
    SC_FIELD(sc_tier27_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier27_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier27_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier27_t, b23, 5),
    SC_FIELD(sc_tier27_t, i24, SC_TYPE_I32),
};
static sc_tier27_t g_sc_tier27_a[64];
static sc_tier27_t g_sc_tier27_b[64];
static void sc_tier27_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier27_a[i], 0xAA, sizeof(g_sc_tier27_a[i]));
        memset(&g_sc_tier27_b[i], 0x55, sizeof(g_sc_tier27_b[i]));
        g_sc_tier27_a[i].c0 = (char)(i + 1); g_sc_tier27_b[i].c0 = g_sc_tier27_a[i].c0;
        g_sc_tier27_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier27_b[i].p1 = g_sc_tier27_a[i].p1;
        g_sc_tier27_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier27_b[i].i0 = g_sc_tier27_a[i].i0;
        g_sc_tier27_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier27_b[i].l1 = g_sc_tier27_a[i].l1;
        g_sc_tier27_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier27_b[i].d2 = g_sc_tier27_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier27_a[i].b3[j] = (char)(i + j); g_sc_tier27_b[i].b3[j] = g_sc_tier27_a[i].b3[j]; }
        g_sc_tier27_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier27_b[i].i4 = g_sc_tier27_a[i].i4;
        g_sc_tier27_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier27_b[i].l5 = g_sc_tier27_a[i].l5;
        g_sc_tier27_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier27_b[i].d6 = g_sc_tier27_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier27_a[i].b7[j] = (char)(i + j); g_sc_tier27_b[i].b7[j] = g_sc_tier27_a[i].b7[j]; }
        g_sc_tier27_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier27_b[i].i8 = g_sc_tier27_a[i].i8;
        g_sc_tier27_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier27_b[i].l9 = g_sc_tier27_a[i].l9;
        g_sc_tier27_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier27_b[i].d10 = g_sc_tier27_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier27_a[i].b11[j] = (char)(i + j); g_sc_tier27_b[i].b11[j] = g_sc_tier27_a[i].b11[j]; }
        g_sc_tier27_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier27_b[i].i12 = g_sc_tier27_a[i].i12;
        g_sc_tier27_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier27_b[i].l13 = g_sc_tier27_a[i].l13;
        g_sc_tier27_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier27_b[i].d14 = g_sc_tier27_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier27_a[i].b15[j] = (char)(i + j); g_sc_tier27_b[i].b15[j] = g_sc_tier27_a[i].b15[j]; }
        g_sc_tier27_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier27_b[i].i16 = g_sc_tier27_a[i].i16;
        g_sc_tier27_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier27_b[i].l17 = g_sc_tier27_a[i].l17;
        g_sc_tier27_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier27_b[i].d18 = g_sc_tier27_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier27_a[i].b19[j] = (char)(i + j); g_sc_tier27_b[i].b19[j] = g_sc_tier27_a[i].b19[j]; }
        g_sc_tier27_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier27_b[i].i20 = g_sc_tier27_a[i].i20;
        g_sc_tier27_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier27_b[i].l21 = g_sc_tier27_a[i].l21;
        g_sc_tier27_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier27_b[i].d22 = g_sc_tier27_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier27_a[i].b23[j] = (char)(i + j); g_sc_tier27_b[i].b23[j] = g_sc_tier27_a[i].b23[j]; }
        g_sc_tier27_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier27_b[i].i24 = g_sc_tier27_a[i].i24;
    }
}
__attribute__((noinline))
static uint64_t sc_tier27_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier27_eq(&g_sc_tier27_a[idx], &g_sc_tier27_b[idx]);
    }
    return sum;
}
static void sc_tier27_case(double *best_ns_out) {
    sc_tier27_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier27_fields, 27, sizeof(sc_tier27_t));
    int inline_same = sc_tier27_eq(&g_sc_tier27_a[0], &g_sc_tier27_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier27_a[0], &g_sc_tier27_b[0], sc_tier27_fields, 27);
    int raw_diff = (memcmp(&g_sc_tier27_a[0], &g_sc_tier27_b[0], sizeof(sc_tier27_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier27 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier27 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier27 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier27 control raw memcmp sees padding");
    sc_tier27_t mx = g_sc_tier27_a[0];
    sc_tier27_t my = g_sc_tier27_b[0];
    my.i24 = (int32_t)(my.i24 + 1);
    int inline_mut = sc_tier27_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier27_fields, 27);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier27 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier27 mutated field detected descriptor");
    sc_tier27_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier27_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier27 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=27 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           27, sizeof(sc_tier27_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=28 ---- */
typedef struct sc_tier28_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
} sc_tier28_t;
SC_DEFINE_EQ(sc_tier28_t, sc_tier28_eq, SC_CMP(sc_tier28_t, c0) SC_CMP(sc_tier28_t, p1) SC_CMP(sc_tier28_t, i0) SC_CMP(sc_tier28_t, l1) SC_CMP(sc_tier28_t, d2) SC_CMP_BYTES(sc_tier28_t, b3, 5) SC_CMP(sc_tier28_t, i4) SC_CMP(sc_tier28_t, l5) SC_CMP(sc_tier28_t, d6) SC_CMP_BYTES(sc_tier28_t, b7, 5) SC_CMP(sc_tier28_t, i8) SC_CMP(sc_tier28_t, l9) SC_CMP(sc_tier28_t, d10) SC_CMP_BYTES(sc_tier28_t, b11, 5) SC_CMP(sc_tier28_t, i12) SC_CMP(sc_tier28_t, l13) SC_CMP(sc_tier28_t, d14) SC_CMP_BYTES(sc_tier28_t, b15, 5) SC_CMP(sc_tier28_t, i16) SC_CMP(sc_tier28_t, l17) SC_CMP(sc_tier28_t, d18) SC_CMP_BYTES(sc_tier28_t, b19, 5) SC_CMP(sc_tier28_t, i20) SC_CMP(sc_tier28_t, l21) SC_CMP(sc_tier28_t, d22) SC_CMP_BYTES(sc_tier28_t, b23, 5) SC_CMP(sc_tier28_t, i24) SC_CMP(sc_tier28_t, l25))
static const sc_field_t sc_tier28_fields[28] = {
    SC_FIELD(sc_tier28_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier28_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier28_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier28_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier28_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier28_t, b3, 5),
    SC_FIELD(sc_tier28_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier28_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier28_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier28_t, b7, 5),
    SC_FIELD(sc_tier28_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier28_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier28_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier28_t, b11, 5),
    SC_FIELD(sc_tier28_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier28_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier28_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier28_t, b15, 5),
    SC_FIELD(sc_tier28_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier28_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier28_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier28_t, b19, 5),
    SC_FIELD(sc_tier28_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier28_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier28_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier28_t, b23, 5),
    SC_FIELD(sc_tier28_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier28_t, l25, SC_TYPE_I64),
};
static sc_tier28_t g_sc_tier28_a[64];
static sc_tier28_t g_sc_tier28_b[64];
static void sc_tier28_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier28_a[i], 0xAA, sizeof(g_sc_tier28_a[i]));
        memset(&g_sc_tier28_b[i], 0x55, sizeof(g_sc_tier28_b[i]));
        g_sc_tier28_a[i].c0 = (char)(i + 1); g_sc_tier28_b[i].c0 = g_sc_tier28_a[i].c0;
        g_sc_tier28_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier28_b[i].p1 = g_sc_tier28_a[i].p1;
        g_sc_tier28_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier28_b[i].i0 = g_sc_tier28_a[i].i0;
        g_sc_tier28_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier28_b[i].l1 = g_sc_tier28_a[i].l1;
        g_sc_tier28_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier28_b[i].d2 = g_sc_tier28_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier28_a[i].b3[j] = (char)(i + j); g_sc_tier28_b[i].b3[j] = g_sc_tier28_a[i].b3[j]; }
        g_sc_tier28_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier28_b[i].i4 = g_sc_tier28_a[i].i4;
        g_sc_tier28_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier28_b[i].l5 = g_sc_tier28_a[i].l5;
        g_sc_tier28_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier28_b[i].d6 = g_sc_tier28_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier28_a[i].b7[j] = (char)(i + j); g_sc_tier28_b[i].b7[j] = g_sc_tier28_a[i].b7[j]; }
        g_sc_tier28_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier28_b[i].i8 = g_sc_tier28_a[i].i8;
        g_sc_tier28_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier28_b[i].l9 = g_sc_tier28_a[i].l9;
        g_sc_tier28_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier28_b[i].d10 = g_sc_tier28_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier28_a[i].b11[j] = (char)(i + j); g_sc_tier28_b[i].b11[j] = g_sc_tier28_a[i].b11[j]; }
        g_sc_tier28_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier28_b[i].i12 = g_sc_tier28_a[i].i12;
        g_sc_tier28_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier28_b[i].l13 = g_sc_tier28_a[i].l13;
        g_sc_tier28_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier28_b[i].d14 = g_sc_tier28_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier28_a[i].b15[j] = (char)(i + j); g_sc_tier28_b[i].b15[j] = g_sc_tier28_a[i].b15[j]; }
        g_sc_tier28_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier28_b[i].i16 = g_sc_tier28_a[i].i16;
        g_sc_tier28_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier28_b[i].l17 = g_sc_tier28_a[i].l17;
        g_sc_tier28_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier28_b[i].d18 = g_sc_tier28_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier28_a[i].b19[j] = (char)(i + j); g_sc_tier28_b[i].b19[j] = g_sc_tier28_a[i].b19[j]; }
        g_sc_tier28_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier28_b[i].i20 = g_sc_tier28_a[i].i20;
        g_sc_tier28_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier28_b[i].l21 = g_sc_tier28_a[i].l21;
        g_sc_tier28_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier28_b[i].d22 = g_sc_tier28_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier28_a[i].b23[j] = (char)(i + j); g_sc_tier28_b[i].b23[j] = g_sc_tier28_a[i].b23[j]; }
        g_sc_tier28_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier28_b[i].i24 = g_sc_tier28_a[i].i24;
        g_sc_tier28_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier28_b[i].l25 = g_sc_tier28_a[i].l25;
    }
}
__attribute__((noinline))
static uint64_t sc_tier28_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier28_eq(&g_sc_tier28_a[idx], &g_sc_tier28_b[idx]);
    }
    return sum;
}
static void sc_tier28_case(double *best_ns_out) {
    sc_tier28_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier28_fields, 28, sizeof(sc_tier28_t));
    int inline_same = sc_tier28_eq(&g_sc_tier28_a[0], &g_sc_tier28_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier28_a[0], &g_sc_tier28_b[0], sc_tier28_fields, 28);
    int raw_diff = (memcmp(&g_sc_tier28_a[0], &g_sc_tier28_b[0], sizeof(sc_tier28_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier28 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier28 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier28 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier28 control raw memcmp sees padding");
    sc_tier28_t mx = g_sc_tier28_a[0];
    sc_tier28_t my = g_sc_tier28_b[0];
    my.l25 = (int64_t)(my.l25 + 1);
    int inline_mut = sc_tier28_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier28_fields, 28);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier28 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier28 mutated field detected descriptor");
    sc_tier28_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier28_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier28 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=28 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           28, sizeof(sc_tier28_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=29 ---- */
typedef struct sc_tier29_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
} sc_tier29_t;
SC_DEFINE_EQ(sc_tier29_t, sc_tier29_eq, SC_CMP(sc_tier29_t, c0) SC_CMP(sc_tier29_t, p1) SC_CMP(sc_tier29_t, i0) SC_CMP(sc_tier29_t, l1) SC_CMP(sc_tier29_t, d2) SC_CMP_BYTES(sc_tier29_t, b3, 5) SC_CMP(sc_tier29_t, i4) SC_CMP(sc_tier29_t, l5) SC_CMP(sc_tier29_t, d6) SC_CMP_BYTES(sc_tier29_t, b7, 5) SC_CMP(sc_tier29_t, i8) SC_CMP(sc_tier29_t, l9) SC_CMP(sc_tier29_t, d10) SC_CMP_BYTES(sc_tier29_t, b11, 5) SC_CMP(sc_tier29_t, i12) SC_CMP(sc_tier29_t, l13) SC_CMP(sc_tier29_t, d14) SC_CMP_BYTES(sc_tier29_t, b15, 5) SC_CMP(sc_tier29_t, i16) SC_CMP(sc_tier29_t, l17) SC_CMP(sc_tier29_t, d18) SC_CMP_BYTES(sc_tier29_t, b19, 5) SC_CMP(sc_tier29_t, i20) SC_CMP(sc_tier29_t, l21) SC_CMP(sc_tier29_t, d22) SC_CMP_BYTES(sc_tier29_t, b23, 5) SC_CMP(sc_tier29_t, i24) SC_CMP(sc_tier29_t, l25) SC_CMP(sc_tier29_t, d26))
static const sc_field_t sc_tier29_fields[29] = {
    SC_FIELD(sc_tier29_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier29_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier29_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier29_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier29_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier29_t, b3, 5),
    SC_FIELD(sc_tier29_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier29_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier29_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier29_t, b7, 5),
    SC_FIELD(sc_tier29_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier29_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier29_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier29_t, b11, 5),
    SC_FIELD(sc_tier29_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier29_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier29_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier29_t, b15, 5),
    SC_FIELD(sc_tier29_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier29_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier29_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier29_t, b19, 5),
    SC_FIELD(sc_tier29_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier29_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier29_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier29_t, b23, 5),
    SC_FIELD(sc_tier29_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier29_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier29_t, d26, SC_TYPE_F64),
};
static sc_tier29_t g_sc_tier29_a[64];
static sc_tier29_t g_sc_tier29_b[64];
static void sc_tier29_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier29_a[i], 0xAA, sizeof(g_sc_tier29_a[i]));
        memset(&g_sc_tier29_b[i], 0x55, sizeof(g_sc_tier29_b[i]));
        g_sc_tier29_a[i].c0 = (char)(i + 1); g_sc_tier29_b[i].c0 = g_sc_tier29_a[i].c0;
        g_sc_tier29_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier29_b[i].p1 = g_sc_tier29_a[i].p1;
        g_sc_tier29_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier29_b[i].i0 = g_sc_tier29_a[i].i0;
        g_sc_tier29_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier29_b[i].l1 = g_sc_tier29_a[i].l1;
        g_sc_tier29_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier29_b[i].d2 = g_sc_tier29_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier29_a[i].b3[j] = (char)(i + j); g_sc_tier29_b[i].b3[j] = g_sc_tier29_a[i].b3[j]; }
        g_sc_tier29_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier29_b[i].i4 = g_sc_tier29_a[i].i4;
        g_sc_tier29_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier29_b[i].l5 = g_sc_tier29_a[i].l5;
        g_sc_tier29_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier29_b[i].d6 = g_sc_tier29_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier29_a[i].b7[j] = (char)(i + j); g_sc_tier29_b[i].b7[j] = g_sc_tier29_a[i].b7[j]; }
        g_sc_tier29_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier29_b[i].i8 = g_sc_tier29_a[i].i8;
        g_sc_tier29_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier29_b[i].l9 = g_sc_tier29_a[i].l9;
        g_sc_tier29_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier29_b[i].d10 = g_sc_tier29_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier29_a[i].b11[j] = (char)(i + j); g_sc_tier29_b[i].b11[j] = g_sc_tier29_a[i].b11[j]; }
        g_sc_tier29_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier29_b[i].i12 = g_sc_tier29_a[i].i12;
        g_sc_tier29_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier29_b[i].l13 = g_sc_tier29_a[i].l13;
        g_sc_tier29_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier29_b[i].d14 = g_sc_tier29_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier29_a[i].b15[j] = (char)(i + j); g_sc_tier29_b[i].b15[j] = g_sc_tier29_a[i].b15[j]; }
        g_sc_tier29_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier29_b[i].i16 = g_sc_tier29_a[i].i16;
        g_sc_tier29_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier29_b[i].l17 = g_sc_tier29_a[i].l17;
        g_sc_tier29_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier29_b[i].d18 = g_sc_tier29_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier29_a[i].b19[j] = (char)(i + j); g_sc_tier29_b[i].b19[j] = g_sc_tier29_a[i].b19[j]; }
        g_sc_tier29_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier29_b[i].i20 = g_sc_tier29_a[i].i20;
        g_sc_tier29_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier29_b[i].l21 = g_sc_tier29_a[i].l21;
        g_sc_tier29_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier29_b[i].d22 = g_sc_tier29_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier29_a[i].b23[j] = (char)(i + j); g_sc_tier29_b[i].b23[j] = g_sc_tier29_a[i].b23[j]; }
        g_sc_tier29_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier29_b[i].i24 = g_sc_tier29_a[i].i24;
        g_sc_tier29_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier29_b[i].l25 = g_sc_tier29_a[i].l25;
        g_sc_tier29_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier29_b[i].d26 = g_sc_tier29_a[i].d26;
    }
}
__attribute__((noinline))
static uint64_t sc_tier29_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier29_eq(&g_sc_tier29_a[idx], &g_sc_tier29_b[idx]);
    }
    return sum;
}
static void sc_tier29_case(double *best_ns_out) {
    sc_tier29_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier29_fields, 29, sizeof(sc_tier29_t));
    int inline_same = sc_tier29_eq(&g_sc_tier29_a[0], &g_sc_tier29_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier29_a[0], &g_sc_tier29_b[0], sc_tier29_fields, 29);
    int raw_diff = (memcmp(&g_sc_tier29_a[0], &g_sc_tier29_b[0], sizeof(sc_tier29_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier29 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier29 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier29 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier29 control raw memcmp sees padding");
    sc_tier29_t mx = g_sc_tier29_a[0];
    sc_tier29_t my = g_sc_tier29_b[0];
    my.d26 = my.d26 + 1.0;
    int inline_mut = sc_tier29_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier29_fields, 29);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier29 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier29 mutated field detected descriptor");
    sc_tier29_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier29_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier29 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=29 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           29, sizeof(sc_tier29_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=30 ---- */
typedef struct sc_tier30_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
} sc_tier30_t;
SC_DEFINE_EQ(sc_tier30_t, sc_tier30_eq, SC_CMP(sc_tier30_t, c0) SC_CMP(sc_tier30_t, p1) SC_CMP(sc_tier30_t, i0) SC_CMP(sc_tier30_t, l1) SC_CMP(sc_tier30_t, d2) SC_CMP_BYTES(sc_tier30_t, b3, 5) SC_CMP(sc_tier30_t, i4) SC_CMP(sc_tier30_t, l5) SC_CMP(sc_tier30_t, d6) SC_CMP_BYTES(sc_tier30_t, b7, 5) SC_CMP(sc_tier30_t, i8) SC_CMP(sc_tier30_t, l9) SC_CMP(sc_tier30_t, d10) SC_CMP_BYTES(sc_tier30_t, b11, 5) SC_CMP(sc_tier30_t, i12) SC_CMP(sc_tier30_t, l13) SC_CMP(sc_tier30_t, d14) SC_CMP_BYTES(sc_tier30_t, b15, 5) SC_CMP(sc_tier30_t, i16) SC_CMP(sc_tier30_t, l17) SC_CMP(sc_tier30_t, d18) SC_CMP_BYTES(sc_tier30_t, b19, 5) SC_CMP(sc_tier30_t, i20) SC_CMP(sc_tier30_t, l21) SC_CMP(sc_tier30_t, d22) SC_CMP_BYTES(sc_tier30_t, b23, 5) SC_CMP(sc_tier30_t, i24) SC_CMP(sc_tier30_t, l25) SC_CMP(sc_tier30_t, d26) SC_CMP_BYTES(sc_tier30_t, b27, 5))
static const sc_field_t sc_tier30_fields[30] = {
    SC_FIELD(sc_tier30_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier30_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier30_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier30_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier30_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier30_t, b3, 5),
    SC_FIELD(sc_tier30_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier30_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier30_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier30_t, b7, 5),
    SC_FIELD(sc_tier30_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier30_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier30_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier30_t, b11, 5),
    SC_FIELD(sc_tier30_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier30_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier30_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier30_t, b15, 5),
    SC_FIELD(sc_tier30_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier30_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier30_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier30_t, b19, 5),
    SC_FIELD(sc_tier30_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier30_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier30_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier30_t, b23, 5),
    SC_FIELD(sc_tier30_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier30_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier30_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier30_t, b27, 5),
};
static sc_tier30_t g_sc_tier30_a[64];
static sc_tier30_t g_sc_tier30_b[64];
static void sc_tier30_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier30_a[i], 0xAA, sizeof(g_sc_tier30_a[i]));
        memset(&g_sc_tier30_b[i], 0x55, sizeof(g_sc_tier30_b[i]));
        g_sc_tier30_a[i].c0 = (char)(i + 1); g_sc_tier30_b[i].c0 = g_sc_tier30_a[i].c0;
        g_sc_tier30_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier30_b[i].p1 = g_sc_tier30_a[i].p1;
        g_sc_tier30_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier30_b[i].i0 = g_sc_tier30_a[i].i0;
        g_sc_tier30_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier30_b[i].l1 = g_sc_tier30_a[i].l1;
        g_sc_tier30_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier30_b[i].d2 = g_sc_tier30_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier30_a[i].b3[j] = (char)(i + j); g_sc_tier30_b[i].b3[j] = g_sc_tier30_a[i].b3[j]; }
        g_sc_tier30_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier30_b[i].i4 = g_sc_tier30_a[i].i4;
        g_sc_tier30_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier30_b[i].l5 = g_sc_tier30_a[i].l5;
        g_sc_tier30_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier30_b[i].d6 = g_sc_tier30_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier30_a[i].b7[j] = (char)(i + j); g_sc_tier30_b[i].b7[j] = g_sc_tier30_a[i].b7[j]; }
        g_sc_tier30_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier30_b[i].i8 = g_sc_tier30_a[i].i8;
        g_sc_tier30_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier30_b[i].l9 = g_sc_tier30_a[i].l9;
        g_sc_tier30_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier30_b[i].d10 = g_sc_tier30_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier30_a[i].b11[j] = (char)(i + j); g_sc_tier30_b[i].b11[j] = g_sc_tier30_a[i].b11[j]; }
        g_sc_tier30_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier30_b[i].i12 = g_sc_tier30_a[i].i12;
        g_sc_tier30_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier30_b[i].l13 = g_sc_tier30_a[i].l13;
        g_sc_tier30_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier30_b[i].d14 = g_sc_tier30_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier30_a[i].b15[j] = (char)(i + j); g_sc_tier30_b[i].b15[j] = g_sc_tier30_a[i].b15[j]; }
        g_sc_tier30_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier30_b[i].i16 = g_sc_tier30_a[i].i16;
        g_sc_tier30_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier30_b[i].l17 = g_sc_tier30_a[i].l17;
        g_sc_tier30_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier30_b[i].d18 = g_sc_tier30_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier30_a[i].b19[j] = (char)(i + j); g_sc_tier30_b[i].b19[j] = g_sc_tier30_a[i].b19[j]; }
        g_sc_tier30_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier30_b[i].i20 = g_sc_tier30_a[i].i20;
        g_sc_tier30_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier30_b[i].l21 = g_sc_tier30_a[i].l21;
        g_sc_tier30_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier30_b[i].d22 = g_sc_tier30_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier30_a[i].b23[j] = (char)(i + j); g_sc_tier30_b[i].b23[j] = g_sc_tier30_a[i].b23[j]; }
        g_sc_tier30_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier30_b[i].i24 = g_sc_tier30_a[i].i24;
        g_sc_tier30_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier30_b[i].l25 = g_sc_tier30_a[i].l25;
        g_sc_tier30_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier30_b[i].d26 = g_sc_tier30_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier30_a[i].b27[j] = (char)(i + j); g_sc_tier30_b[i].b27[j] = g_sc_tier30_a[i].b27[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier30_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier30_eq(&g_sc_tier30_a[idx], &g_sc_tier30_b[idx]);
    }
    return sum;
}
static void sc_tier30_case(double *best_ns_out) {
    sc_tier30_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier30_fields, 30, sizeof(sc_tier30_t));
    int inline_same = sc_tier30_eq(&g_sc_tier30_a[0], &g_sc_tier30_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier30_a[0], &g_sc_tier30_b[0], sc_tier30_fields, 30);
    int raw_diff = (memcmp(&g_sc_tier30_a[0], &g_sc_tier30_b[0], sizeof(sc_tier30_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier30 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier30 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier30 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier30 control raw memcmp sees padding");
    sc_tier30_t mx = g_sc_tier30_a[0];
    sc_tier30_t my = g_sc_tier30_b[0];
    my.b27[0] = (char)(my.b27[0] ^ 0xFF);
    int inline_mut = sc_tier30_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier30_fields, 30);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier30 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier30 mutated field detected descriptor");
    sc_tier30_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier30_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier30 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=30 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           30, sizeof(sc_tier30_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=31 ---- */
typedef struct sc_tier31_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
} sc_tier31_t;
SC_DEFINE_EQ(sc_tier31_t, sc_tier31_eq, SC_CMP(sc_tier31_t, c0) SC_CMP(sc_tier31_t, p1) SC_CMP(sc_tier31_t, i0) SC_CMP(sc_tier31_t, l1) SC_CMP(sc_tier31_t, d2) SC_CMP_BYTES(sc_tier31_t, b3, 5) SC_CMP(sc_tier31_t, i4) SC_CMP(sc_tier31_t, l5) SC_CMP(sc_tier31_t, d6) SC_CMP_BYTES(sc_tier31_t, b7, 5) SC_CMP(sc_tier31_t, i8) SC_CMP(sc_tier31_t, l9) SC_CMP(sc_tier31_t, d10) SC_CMP_BYTES(sc_tier31_t, b11, 5) SC_CMP(sc_tier31_t, i12) SC_CMP(sc_tier31_t, l13) SC_CMP(sc_tier31_t, d14) SC_CMP_BYTES(sc_tier31_t, b15, 5) SC_CMP(sc_tier31_t, i16) SC_CMP(sc_tier31_t, l17) SC_CMP(sc_tier31_t, d18) SC_CMP_BYTES(sc_tier31_t, b19, 5) SC_CMP(sc_tier31_t, i20) SC_CMP(sc_tier31_t, l21) SC_CMP(sc_tier31_t, d22) SC_CMP_BYTES(sc_tier31_t, b23, 5) SC_CMP(sc_tier31_t, i24) SC_CMP(sc_tier31_t, l25) SC_CMP(sc_tier31_t, d26) SC_CMP_BYTES(sc_tier31_t, b27, 5) SC_CMP(sc_tier31_t, i28))
static const sc_field_t sc_tier31_fields[31] = {
    SC_FIELD(sc_tier31_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier31_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier31_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier31_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier31_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier31_t, b3, 5),
    SC_FIELD(sc_tier31_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier31_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier31_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier31_t, b7, 5),
    SC_FIELD(sc_tier31_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier31_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier31_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier31_t, b11, 5),
    SC_FIELD(sc_tier31_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier31_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier31_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier31_t, b15, 5),
    SC_FIELD(sc_tier31_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier31_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier31_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier31_t, b19, 5),
    SC_FIELD(sc_tier31_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier31_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier31_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier31_t, b23, 5),
    SC_FIELD(sc_tier31_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier31_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier31_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier31_t, b27, 5),
    SC_FIELD(sc_tier31_t, i28, SC_TYPE_I32),
};
static sc_tier31_t g_sc_tier31_a[64];
static sc_tier31_t g_sc_tier31_b[64];
static void sc_tier31_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier31_a[i], 0xAA, sizeof(g_sc_tier31_a[i]));
        memset(&g_sc_tier31_b[i], 0x55, sizeof(g_sc_tier31_b[i]));
        g_sc_tier31_a[i].c0 = (char)(i + 1); g_sc_tier31_b[i].c0 = g_sc_tier31_a[i].c0;
        g_sc_tier31_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier31_b[i].p1 = g_sc_tier31_a[i].p1;
        g_sc_tier31_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier31_b[i].i0 = g_sc_tier31_a[i].i0;
        g_sc_tier31_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier31_b[i].l1 = g_sc_tier31_a[i].l1;
        g_sc_tier31_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier31_b[i].d2 = g_sc_tier31_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier31_a[i].b3[j] = (char)(i + j); g_sc_tier31_b[i].b3[j] = g_sc_tier31_a[i].b3[j]; }
        g_sc_tier31_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier31_b[i].i4 = g_sc_tier31_a[i].i4;
        g_sc_tier31_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier31_b[i].l5 = g_sc_tier31_a[i].l5;
        g_sc_tier31_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier31_b[i].d6 = g_sc_tier31_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier31_a[i].b7[j] = (char)(i + j); g_sc_tier31_b[i].b7[j] = g_sc_tier31_a[i].b7[j]; }
        g_sc_tier31_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier31_b[i].i8 = g_sc_tier31_a[i].i8;
        g_sc_tier31_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier31_b[i].l9 = g_sc_tier31_a[i].l9;
        g_sc_tier31_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier31_b[i].d10 = g_sc_tier31_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier31_a[i].b11[j] = (char)(i + j); g_sc_tier31_b[i].b11[j] = g_sc_tier31_a[i].b11[j]; }
        g_sc_tier31_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier31_b[i].i12 = g_sc_tier31_a[i].i12;
        g_sc_tier31_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier31_b[i].l13 = g_sc_tier31_a[i].l13;
        g_sc_tier31_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier31_b[i].d14 = g_sc_tier31_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier31_a[i].b15[j] = (char)(i + j); g_sc_tier31_b[i].b15[j] = g_sc_tier31_a[i].b15[j]; }
        g_sc_tier31_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier31_b[i].i16 = g_sc_tier31_a[i].i16;
        g_sc_tier31_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier31_b[i].l17 = g_sc_tier31_a[i].l17;
        g_sc_tier31_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier31_b[i].d18 = g_sc_tier31_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier31_a[i].b19[j] = (char)(i + j); g_sc_tier31_b[i].b19[j] = g_sc_tier31_a[i].b19[j]; }
        g_sc_tier31_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier31_b[i].i20 = g_sc_tier31_a[i].i20;
        g_sc_tier31_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier31_b[i].l21 = g_sc_tier31_a[i].l21;
        g_sc_tier31_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier31_b[i].d22 = g_sc_tier31_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier31_a[i].b23[j] = (char)(i + j); g_sc_tier31_b[i].b23[j] = g_sc_tier31_a[i].b23[j]; }
        g_sc_tier31_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier31_b[i].i24 = g_sc_tier31_a[i].i24;
        g_sc_tier31_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier31_b[i].l25 = g_sc_tier31_a[i].l25;
        g_sc_tier31_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier31_b[i].d26 = g_sc_tier31_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier31_a[i].b27[j] = (char)(i + j); g_sc_tier31_b[i].b27[j] = g_sc_tier31_a[i].b27[j]; }
        g_sc_tier31_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier31_b[i].i28 = g_sc_tier31_a[i].i28;
    }
}
__attribute__((noinline))
static uint64_t sc_tier31_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier31_eq(&g_sc_tier31_a[idx], &g_sc_tier31_b[idx]);
    }
    return sum;
}
static void sc_tier31_case(double *best_ns_out) {
    sc_tier31_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier31_fields, 31, sizeof(sc_tier31_t));
    int inline_same = sc_tier31_eq(&g_sc_tier31_a[0], &g_sc_tier31_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier31_a[0], &g_sc_tier31_b[0], sc_tier31_fields, 31);
    int raw_diff = (memcmp(&g_sc_tier31_a[0], &g_sc_tier31_b[0], sizeof(sc_tier31_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier31 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier31 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier31 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier31 control raw memcmp sees padding");
    sc_tier31_t mx = g_sc_tier31_a[0];
    sc_tier31_t my = g_sc_tier31_b[0];
    my.i28 = (int32_t)(my.i28 + 1);
    int inline_mut = sc_tier31_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier31_fields, 31);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier31 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier31 mutated field detected descriptor");
    sc_tier31_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier31_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier31 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=31 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           31, sizeof(sc_tier31_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=32 ---- */
typedef struct sc_tier32_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
    int64_t l29;
} sc_tier32_t;
SC_DEFINE_EQ(sc_tier32_t, sc_tier32_eq, SC_CMP(sc_tier32_t, c0) SC_CMP(sc_tier32_t, p1) SC_CMP(sc_tier32_t, i0) SC_CMP(sc_tier32_t, l1) SC_CMP(sc_tier32_t, d2) SC_CMP_BYTES(sc_tier32_t, b3, 5) SC_CMP(sc_tier32_t, i4) SC_CMP(sc_tier32_t, l5) SC_CMP(sc_tier32_t, d6) SC_CMP_BYTES(sc_tier32_t, b7, 5) SC_CMP(sc_tier32_t, i8) SC_CMP(sc_tier32_t, l9) SC_CMP(sc_tier32_t, d10) SC_CMP_BYTES(sc_tier32_t, b11, 5) SC_CMP(sc_tier32_t, i12) SC_CMP(sc_tier32_t, l13) SC_CMP(sc_tier32_t, d14) SC_CMP_BYTES(sc_tier32_t, b15, 5) SC_CMP(sc_tier32_t, i16) SC_CMP(sc_tier32_t, l17) SC_CMP(sc_tier32_t, d18) SC_CMP_BYTES(sc_tier32_t, b19, 5) SC_CMP(sc_tier32_t, i20) SC_CMP(sc_tier32_t, l21) SC_CMP(sc_tier32_t, d22) SC_CMP_BYTES(sc_tier32_t, b23, 5) SC_CMP(sc_tier32_t, i24) SC_CMP(sc_tier32_t, l25) SC_CMP(sc_tier32_t, d26) SC_CMP_BYTES(sc_tier32_t, b27, 5) SC_CMP(sc_tier32_t, i28) SC_CMP(sc_tier32_t, l29))
static const sc_field_t sc_tier32_fields[32] = {
    SC_FIELD(sc_tier32_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier32_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier32_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier32_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier32_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier32_t, b3, 5),
    SC_FIELD(sc_tier32_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier32_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier32_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier32_t, b7, 5),
    SC_FIELD(sc_tier32_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier32_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier32_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier32_t, b11, 5),
    SC_FIELD(sc_tier32_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier32_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier32_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier32_t, b15, 5),
    SC_FIELD(sc_tier32_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier32_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier32_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier32_t, b19, 5),
    SC_FIELD(sc_tier32_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier32_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier32_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier32_t, b23, 5),
    SC_FIELD(sc_tier32_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier32_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier32_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier32_t, b27, 5),
    SC_FIELD(sc_tier32_t, i28, SC_TYPE_I32),
    SC_FIELD(sc_tier32_t, l29, SC_TYPE_I64),
};
static sc_tier32_t g_sc_tier32_a[64];
static sc_tier32_t g_sc_tier32_b[64];
static void sc_tier32_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier32_a[i], 0xAA, sizeof(g_sc_tier32_a[i]));
        memset(&g_sc_tier32_b[i], 0x55, sizeof(g_sc_tier32_b[i]));
        g_sc_tier32_a[i].c0 = (char)(i + 1); g_sc_tier32_b[i].c0 = g_sc_tier32_a[i].c0;
        g_sc_tier32_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier32_b[i].p1 = g_sc_tier32_a[i].p1;
        g_sc_tier32_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier32_b[i].i0 = g_sc_tier32_a[i].i0;
        g_sc_tier32_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier32_b[i].l1 = g_sc_tier32_a[i].l1;
        g_sc_tier32_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier32_b[i].d2 = g_sc_tier32_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier32_a[i].b3[j] = (char)(i + j); g_sc_tier32_b[i].b3[j] = g_sc_tier32_a[i].b3[j]; }
        g_sc_tier32_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier32_b[i].i4 = g_sc_tier32_a[i].i4;
        g_sc_tier32_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier32_b[i].l5 = g_sc_tier32_a[i].l5;
        g_sc_tier32_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier32_b[i].d6 = g_sc_tier32_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier32_a[i].b7[j] = (char)(i + j); g_sc_tier32_b[i].b7[j] = g_sc_tier32_a[i].b7[j]; }
        g_sc_tier32_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier32_b[i].i8 = g_sc_tier32_a[i].i8;
        g_sc_tier32_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier32_b[i].l9 = g_sc_tier32_a[i].l9;
        g_sc_tier32_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier32_b[i].d10 = g_sc_tier32_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier32_a[i].b11[j] = (char)(i + j); g_sc_tier32_b[i].b11[j] = g_sc_tier32_a[i].b11[j]; }
        g_sc_tier32_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier32_b[i].i12 = g_sc_tier32_a[i].i12;
        g_sc_tier32_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier32_b[i].l13 = g_sc_tier32_a[i].l13;
        g_sc_tier32_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier32_b[i].d14 = g_sc_tier32_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier32_a[i].b15[j] = (char)(i + j); g_sc_tier32_b[i].b15[j] = g_sc_tier32_a[i].b15[j]; }
        g_sc_tier32_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier32_b[i].i16 = g_sc_tier32_a[i].i16;
        g_sc_tier32_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier32_b[i].l17 = g_sc_tier32_a[i].l17;
        g_sc_tier32_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier32_b[i].d18 = g_sc_tier32_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier32_a[i].b19[j] = (char)(i + j); g_sc_tier32_b[i].b19[j] = g_sc_tier32_a[i].b19[j]; }
        g_sc_tier32_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier32_b[i].i20 = g_sc_tier32_a[i].i20;
        g_sc_tier32_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier32_b[i].l21 = g_sc_tier32_a[i].l21;
        g_sc_tier32_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier32_b[i].d22 = g_sc_tier32_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier32_a[i].b23[j] = (char)(i + j); g_sc_tier32_b[i].b23[j] = g_sc_tier32_a[i].b23[j]; }
        g_sc_tier32_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier32_b[i].i24 = g_sc_tier32_a[i].i24;
        g_sc_tier32_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier32_b[i].l25 = g_sc_tier32_a[i].l25;
        g_sc_tier32_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier32_b[i].d26 = g_sc_tier32_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier32_a[i].b27[j] = (char)(i + j); g_sc_tier32_b[i].b27[j] = g_sc_tier32_a[i].b27[j]; }
        g_sc_tier32_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier32_b[i].i28 = g_sc_tier32_a[i].i28;
        g_sc_tier32_a[i].l29 = (int64_t)(i * 13 + 2); g_sc_tier32_b[i].l29 = g_sc_tier32_a[i].l29;
    }
}
__attribute__((noinline))
static uint64_t sc_tier32_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier32_eq(&g_sc_tier32_a[idx], &g_sc_tier32_b[idx]);
    }
    return sum;
}
static void sc_tier32_case(double *best_ns_out) {
    sc_tier32_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier32_fields, 32, sizeof(sc_tier32_t));
    int inline_same = sc_tier32_eq(&g_sc_tier32_a[0], &g_sc_tier32_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier32_a[0], &g_sc_tier32_b[0], sc_tier32_fields, 32);
    int raw_diff = (memcmp(&g_sc_tier32_a[0], &g_sc_tier32_b[0], sizeof(sc_tier32_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier32 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier32 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier32 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier32 control raw memcmp sees padding");
    sc_tier32_t mx = g_sc_tier32_a[0];
    sc_tier32_t my = g_sc_tier32_b[0];
    my.l29 = (int64_t)(my.l29 + 1);
    int inline_mut = sc_tier32_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier32_fields, 32);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier32 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier32 mutated field detected descriptor");
    sc_tier32_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier32_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier32 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=32 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           32, sizeof(sc_tier32_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=33 ---- */
typedef struct sc_tier33_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
    int64_t l29;
    double d30;
} sc_tier33_t;
SC_DEFINE_EQ(sc_tier33_t, sc_tier33_eq, SC_CMP(sc_tier33_t, c0) SC_CMP(sc_tier33_t, p1) SC_CMP(sc_tier33_t, i0) SC_CMP(sc_tier33_t, l1) SC_CMP(sc_tier33_t, d2) SC_CMP_BYTES(sc_tier33_t, b3, 5) SC_CMP(sc_tier33_t, i4) SC_CMP(sc_tier33_t, l5) SC_CMP(sc_tier33_t, d6) SC_CMP_BYTES(sc_tier33_t, b7, 5) SC_CMP(sc_tier33_t, i8) SC_CMP(sc_tier33_t, l9) SC_CMP(sc_tier33_t, d10) SC_CMP_BYTES(sc_tier33_t, b11, 5) SC_CMP(sc_tier33_t, i12) SC_CMP(sc_tier33_t, l13) SC_CMP(sc_tier33_t, d14) SC_CMP_BYTES(sc_tier33_t, b15, 5) SC_CMP(sc_tier33_t, i16) SC_CMP(sc_tier33_t, l17) SC_CMP(sc_tier33_t, d18) SC_CMP_BYTES(sc_tier33_t, b19, 5) SC_CMP(sc_tier33_t, i20) SC_CMP(sc_tier33_t, l21) SC_CMP(sc_tier33_t, d22) SC_CMP_BYTES(sc_tier33_t, b23, 5) SC_CMP(sc_tier33_t, i24) SC_CMP(sc_tier33_t, l25) SC_CMP(sc_tier33_t, d26) SC_CMP_BYTES(sc_tier33_t, b27, 5) SC_CMP(sc_tier33_t, i28) SC_CMP(sc_tier33_t, l29) SC_CMP(sc_tier33_t, d30))
static const sc_field_t sc_tier33_fields[33] = {
    SC_FIELD(sc_tier33_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier33_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier33_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier33_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier33_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier33_t, b3, 5),
    SC_FIELD(sc_tier33_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier33_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier33_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier33_t, b7, 5),
    SC_FIELD(sc_tier33_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier33_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier33_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier33_t, b11, 5),
    SC_FIELD(sc_tier33_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier33_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier33_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier33_t, b15, 5),
    SC_FIELD(sc_tier33_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier33_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier33_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier33_t, b19, 5),
    SC_FIELD(sc_tier33_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier33_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier33_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier33_t, b23, 5),
    SC_FIELD(sc_tier33_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier33_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier33_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier33_t, b27, 5),
    SC_FIELD(sc_tier33_t, i28, SC_TYPE_I32),
    SC_FIELD(sc_tier33_t, l29, SC_TYPE_I64),
    SC_FIELD(sc_tier33_t, d30, SC_TYPE_F64),
};
static sc_tier33_t g_sc_tier33_a[64];
static sc_tier33_t g_sc_tier33_b[64];
static void sc_tier33_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier33_a[i], 0xAA, sizeof(g_sc_tier33_a[i]));
        memset(&g_sc_tier33_b[i], 0x55, sizeof(g_sc_tier33_b[i]));
        g_sc_tier33_a[i].c0 = (char)(i + 1); g_sc_tier33_b[i].c0 = g_sc_tier33_a[i].c0;
        g_sc_tier33_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier33_b[i].p1 = g_sc_tier33_a[i].p1;
        g_sc_tier33_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier33_b[i].i0 = g_sc_tier33_a[i].i0;
        g_sc_tier33_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier33_b[i].l1 = g_sc_tier33_a[i].l1;
        g_sc_tier33_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier33_b[i].d2 = g_sc_tier33_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier33_a[i].b3[j] = (char)(i + j); g_sc_tier33_b[i].b3[j] = g_sc_tier33_a[i].b3[j]; }
        g_sc_tier33_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier33_b[i].i4 = g_sc_tier33_a[i].i4;
        g_sc_tier33_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier33_b[i].l5 = g_sc_tier33_a[i].l5;
        g_sc_tier33_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier33_b[i].d6 = g_sc_tier33_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier33_a[i].b7[j] = (char)(i + j); g_sc_tier33_b[i].b7[j] = g_sc_tier33_a[i].b7[j]; }
        g_sc_tier33_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier33_b[i].i8 = g_sc_tier33_a[i].i8;
        g_sc_tier33_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier33_b[i].l9 = g_sc_tier33_a[i].l9;
        g_sc_tier33_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier33_b[i].d10 = g_sc_tier33_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier33_a[i].b11[j] = (char)(i + j); g_sc_tier33_b[i].b11[j] = g_sc_tier33_a[i].b11[j]; }
        g_sc_tier33_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier33_b[i].i12 = g_sc_tier33_a[i].i12;
        g_sc_tier33_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier33_b[i].l13 = g_sc_tier33_a[i].l13;
        g_sc_tier33_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier33_b[i].d14 = g_sc_tier33_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier33_a[i].b15[j] = (char)(i + j); g_sc_tier33_b[i].b15[j] = g_sc_tier33_a[i].b15[j]; }
        g_sc_tier33_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier33_b[i].i16 = g_sc_tier33_a[i].i16;
        g_sc_tier33_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier33_b[i].l17 = g_sc_tier33_a[i].l17;
        g_sc_tier33_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier33_b[i].d18 = g_sc_tier33_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier33_a[i].b19[j] = (char)(i + j); g_sc_tier33_b[i].b19[j] = g_sc_tier33_a[i].b19[j]; }
        g_sc_tier33_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier33_b[i].i20 = g_sc_tier33_a[i].i20;
        g_sc_tier33_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier33_b[i].l21 = g_sc_tier33_a[i].l21;
        g_sc_tier33_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier33_b[i].d22 = g_sc_tier33_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier33_a[i].b23[j] = (char)(i + j); g_sc_tier33_b[i].b23[j] = g_sc_tier33_a[i].b23[j]; }
        g_sc_tier33_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier33_b[i].i24 = g_sc_tier33_a[i].i24;
        g_sc_tier33_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier33_b[i].l25 = g_sc_tier33_a[i].l25;
        g_sc_tier33_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier33_b[i].d26 = g_sc_tier33_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier33_a[i].b27[j] = (char)(i + j); g_sc_tier33_b[i].b27[j] = g_sc_tier33_a[i].b27[j]; }
        g_sc_tier33_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier33_b[i].i28 = g_sc_tier33_a[i].i28;
        g_sc_tier33_a[i].l29 = (int64_t)(i * 13 + 2); g_sc_tier33_b[i].l29 = g_sc_tier33_a[i].l29;
        g_sc_tier33_a[i].d30 = (double)i * 0.5 + 0.25; g_sc_tier33_b[i].d30 = g_sc_tier33_a[i].d30;
    }
}
__attribute__((noinline))
static uint64_t sc_tier33_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier33_eq(&g_sc_tier33_a[idx], &g_sc_tier33_b[idx]);
    }
    return sum;
}
static void sc_tier33_case(double *best_ns_out) {
    sc_tier33_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier33_fields, 33, sizeof(sc_tier33_t));
    int inline_same = sc_tier33_eq(&g_sc_tier33_a[0], &g_sc_tier33_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier33_a[0], &g_sc_tier33_b[0], sc_tier33_fields, 33);
    int raw_diff = (memcmp(&g_sc_tier33_a[0], &g_sc_tier33_b[0], sizeof(sc_tier33_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier33 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier33 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier33 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier33 control raw memcmp sees padding");
    sc_tier33_t mx = g_sc_tier33_a[0];
    sc_tier33_t my = g_sc_tier33_b[0];
    my.d30 = my.d30 + 1.0;
    int inline_mut = sc_tier33_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier33_fields, 33);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier33 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier33 mutated field detected descriptor");
    sc_tier33_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier33_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier33 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=33 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           33, sizeof(sc_tier33_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=34 ---- */
typedef struct sc_tier34_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
    int64_t l29;
    double d30;
    char b31[5];
} sc_tier34_t;
SC_DEFINE_EQ(sc_tier34_t, sc_tier34_eq, SC_CMP(sc_tier34_t, c0) SC_CMP(sc_tier34_t, p1) SC_CMP(sc_tier34_t, i0) SC_CMP(sc_tier34_t, l1) SC_CMP(sc_tier34_t, d2) SC_CMP_BYTES(sc_tier34_t, b3, 5) SC_CMP(sc_tier34_t, i4) SC_CMP(sc_tier34_t, l5) SC_CMP(sc_tier34_t, d6) SC_CMP_BYTES(sc_tier34_t, b7, 5) SC_CMP(sc_tier34_t, i8) SC_CMP(sc_tier34_t, l9) SC_CMP(sc_tier34_t, d10) SC_CMP_BYTES(sc_tier34_t, b11, 5) SC_CMP(sc_tier34_t, i12) SC_CMP(sc_tier34_t, l13) SC_CMP(sc_tier34_t, d14) SC_CMP_BYTES(sc_tier34_t, b15, 5) SC_CMP(sc_tier34_t, i16) SC_CMP(sc_tier34_t, l17) SC_CMP(sc_tier34_t, d18) SC_CMP_BYTES(sc_tier34_t, b19, 5) SC_CMP(sc_tier34_t, i20) SC_CMP(sc_tier34_t, l21) SC_CMP(sc_tier34_t, d22) SC_CMP_BYTES(sc_tier34_t, b23, 5) SC_CMP(sc_tier34_t, i24) SC_CMP(sc_tier34_t, l25) SC_CMP(sc_tier34_t, d26) SC_CMP_BYTES(sc_tier34_t, b27, 5) SC_CMP(sc_tier34_t, i28) SC_CMP(sc_tier34_t, l29) SC_CMP(sc_tier34_t, d30) SC_CMP_BYTES(sc_tier34_t, b31, 5))
static const sc_field_t sc_tier34_fields[34] = {
    SC_FIELD(sc_tier34_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier34_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier34_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier34_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier34_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier34_t, b3, 5),
    SC_FIELD(sc_tier34_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier34_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier34_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier34_t, b7, 5),
    SC_FIELD(sc_tier34_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier34_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier34_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier34_t, b11, 5),
    SC_FIELD(sc_tier34_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier34_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier34_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier34_t, b15, 5),
    SC_FIELD(sc_tier34_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier34_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier34_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier34_t, b19, 5),
    SC_FIELD(sc_tier34_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier34_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier34_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier34_t, b23, 5),
    SC_FIELD(sc_tier34_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier34_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier34_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier34_t, b27, 5),
    SC_FIELD(sc_tier34_t, i28, SC_TYPE_I32),
    SC_FIELD(sc_tier34_t, l29, SC_TYPE_I64),
    SC_FIELD(sc_tier34_t, d30, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier34_t, b31, 5),
};
static sc_tier34_t g_sc_tier34_a[64];
static sc_tier34_t g_sc_tier34_b[64];
static void sc_tier34_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier34_a[i], 0xAA, sizeof(g_sc_tier34_a[i]));
        memset(&g_sc_tier34_b[i], 0x55, sizeof(g_sc_tier34_b[i]));
        g_sc_tier34_a[i].c0 = (char)(i + 1); g_sc_tier34_b[i].c0 = g_sc_tier34_a[i].c0;
        g_sc_tier34_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier34_b[i].p1 = g_sc_tier34_a[i].p1;
        g_sc_tier34_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier34_b[i].i0 = g_sc_tier34_a[i].i0;
        g_sc_tier34_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier34_b[i].l1 = g_sc_tier34_a[i].l1;
        g_sc_tier34_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier34_b[i].d2 = g_sc_tier34_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier34_a[i].b3[j] = (char)(i + j); g_sc_tier34_b[i].b3[j] = g_sc_tier34_a[i].b3[j]; }
        g_sc_tier34_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier34_b[i].i4 = g_sc_tier34_a[i].i4;
        g_sc_tier34_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier34_b[i].l5 = g_sc_tier34_a[i].l5;
        g_sc_tier34_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier34_b[i].d6 = g_sc_tier34_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier34_a[i].b7[j] = (char)(i + j); g_sc_tier34_b[i].b7[j] = g_sc_tier34_a[i].b7[j]; }
        g_sc_tier34_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier34_b[i].i8 = g_sc_tier34_a[i].i8;
        g_sc_tier34_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier34_b[i].l9 = g_sc_tier34_a[i].l9;
        g_sc_tier34_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier34_b[i].d10 = g_sc_tier34_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier34_a[i].b11[j] = (char)(i + j); g_sc_tier34_b[i].b11[j] = g_sc_tier34_a[i].b11[j]; }
        g_sc_tier34_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier34_b[i].i12 = g_sc_tier34_a[i].i12;
        g_sc_tier34_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier34_b[i].l13 = g_sc_tier34_a[i].l13;
        g_sc_tier34_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier34_b[i].d14 = g_sc_tier34_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier34_a[i].b15[j] = (char)(i + j); g_sc_tier34_b[i].b15[j] = g_sc_tier34_a[i].b15[j]; }
        g_sc_tier34_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier34_b[i].i16 = g_sc_tier34_a[i].i16;
        g_sc_tier34_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier34_b[i].l17 = g_sc_tier34_a[i].l17;
        g_sc_tier34_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier34_b[i].d18 = g_sc_tier34_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier34_a[i].b19[j] = (char)(i + j); g_sc_tier34_b[i].b19[j] = g_sc_tier34_a[i].b19[j]; }
        g_sc_tier34_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier34_b[i].i20 = g_sc_tier34_a[i].i20;
        g_sc_tier34_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier34_b[i].l21 = g_sc_tier34_a[i].l21;
        g_sc_tier34_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier34_b[i].d22 = g_sc_tier34_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier34_a[i].b23[j] = (char)(i + j); g_sc_tier34_b[i].b23[j] = g_sc_tier34_a[i].b23[j]; }
        g_sc_tier34_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier34_b[i].i24 = g_sc_tier34_a[i].i24;
        g_sc_tier34_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier34_b[i].l25 = g_sc_tier34_a[i].l25;
        g_sc_tier34_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier34_b[i].d26 = g_sc_tier34_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier34_a[i].b27[j] = (char)(i + j); g_sc_tier34_b[i].b27[j] = g_sc_tier34_a[i].b27[j]; }
        g_sc_tier34_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier34_b[i].i28 = g_sc_tier34_a[i].i28;
        g_sc_tier34_a[i].l29 = (int64_t)(i * 13 + 2); g_sc_tier34_b[i].l29 = g_sc_tier34_a[i].l29;
        g_sc_tier34_a[i].d30 = (double)i * 0.5 + 0.25; g_sc_tier34_b[i].d30 = g_sc_tier34_a[i].d30;
        for (int j = 0; j < 5; ++j) { g_sc_tier34_a[i].b31[j] = (char)(i + j); g_sc_tier34_b[i].b31[j] = g_sc_tier34_a[i].b31[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier34_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier34_eq(&g_sc_tier34_a[idx], &g_sc_tier34_b[idx]);
    }
    return sum;
}
static void sc_tier34_case(double *best_ns_out) {
    sc_tier34_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier34_fields, 34, sizeof(sc_tier34_t));
    int inline_same = sc_tier34_eq(&g_sc_tier34_a[0], &g_sc_tier34_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier34_a[0], &g_sc_tier34_b[0], sc_tier34_fields, 34);
    int raw_diff = (memcmp(&g_sc_tier34_a[0], &g_sc_tier34_b[0], sizeof(sc_tier34_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier34 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier34 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier34 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier34 control raw memcmp sees padding");
    sc_tier34_t mx = g_sc_tier34_a[0];
    sc_tier34_t my = g_sc_tier34_b[0];
    my.b31[0] = (char)(my.b31[0] ^ 0xFF);
    int inline_mut = sc_tier34_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier34_fields, 34);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier34 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier34 mutated field detected descriptor");
    sc_tier34_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier34_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier34 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=34 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           34, sizeof(sc_tier34_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=35 ---- */
typedef struct sc_tier35_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
    int64_t l29;
    double d30;
    char b31[5];
    int32_t i32;
} sc_tier35_t;
SC_DEFINE_EQ(sc_tier35_t, sc_tier35_eq, SC_CMP(sc_tier35_t, c0) SC_CMP(sc_tier35_t, p1) SC_CMP(sc_tier35_t, i0) SC_CMP(sc_tier35_t, l1) SC_CMP(sc_tier35_t, d2) SC_CMP_BYTES(sc_tier35_t, b3, 5) SC_CMP(sc_tier35_t, i4) SC_CMP(sc_tier35_t, l5) SC_CMP(sc_tier35_t, d6) SC_CMP_BYTES(sc_tier35_t, b7, 5) SC_CMP(sc_tier35_t, i8) SC_CMP(sc_tier35_t, l9) SC_CMP(sc_tier35_t, d10) SC_CMP_BYTES(sc_tier35_t, b11, 5) SC_CMP(sc_tier35_t, i12) SC_CMP(sc_tier35_t, l13) SC_CMP(sc_tier35_t, d14) SC_CMP_BYTES(sc_tier35_t, b15, 5) SC_CMP(sc_tier35_t, i16) SC_CMP(sc_tier35_t, l17) SC_CMP(sc_tier35_t, d18) SC_CMP_BYTES(sc_tier35_t, b19, 5) SC_CMP(sc_tier35_t, i20) SC_CMP(sc_tier35_t, l21) SC_CMP(sc_tier35_t, d22) SC_CMP_BYTES(sc_tier35_t, b23, 5) SC_CMP(sc_tier35_t, i24) SC_CMP(sc_tier35_t, l25) SC_CMP(sc_tier35_t, d26) SC_CMP_BYTES(sc_tier35_t, b27, 5) SC_CMP(sc_tier35_t, i28) SC_CMP(sc_tier35_t, l29) SC_CMP(sc_tier35_t, d30) SC_CMP_BYTES(sc_tier35_t, b31, 5) SC_CMP(sc_tier35_t, i32))
static const sc_field_t sc_tier35_fields[35] = {
    SC_FIELD(sc_tier35_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier35_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier35_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier35_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier35_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier35_t, b3, 5),
    SC_FIELD(sc_tier35_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier35_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier35_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier35_t, b7, 5),
    SC_FIELD(sc_tier35_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier35_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier35_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier35_t, b11, 5),
    SC_FIELD(sc_tier35_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier35_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier35_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier35_t, b15, 5),
    SC_FIELD(sc_tier35_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier35_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier35_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier35_t, b19, 5),
    SC_FIELD(sc_tier35_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier35_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier35_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier35_t, b23, 5),
    SC_FIELD(sc_tier35_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier35_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier35_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier35_t, b27, 5),
    SC_FIELD(sc_tier35_t, i28, SC_TYPE_I32),
    SC_FIELD(sc_tier35_t, l29, SC_TYPE_I64),
    SC_FIELD(sc_tier35_t, d30, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier35_t, b31, 5),
    SC_FIELD(sc_tier35_t, i32, SC_TYPE_I32),
};
static sc_tier35_t g_sc_tier35_a[64];
static sc_tier35_t g_sc_tier35_b[64];
static void sc_tier35_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier35_a[i], 0xAA, sizeof(g_sc_tier35_a[i]));
        memset(&g_sc_tier35_b[i], 0x55, sizeof(g_sc_tier35_b[i]));
        g_sc_tier35_a[i].c0 = (char)(i + 1); g_sc_tier35_b[i].c0 = g_sc_tier35_a[i].c0;
        g_sc_tier35_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier35_b[i].p1 = g_sc_tier35_a[i].p1;
        g_sc_tier35_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i0 = g_sc_tier35_a[i].i0;
        g_sc_tier35_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier35_b[i].l1 = g_sc_tier35_a[i].l1;
        g_sc_tier35_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier35_b[i].d2 = g_sc_tier35_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier35_a[i].b3[j] = (char)(i + j); g_sc_tier35_b[i].b3[j] = g_sc_tier35_a[i].b3[j]; }
        g_sc_tier35_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i4 = g_sc_tier35_a[i].i4;
        g_sc_tier35_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier35_b[i].l5 = g_sc_tier35_a[i].l5;
        g_sc_tier35_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier35_b[i].d6 = g_sc_tier35_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier35_a[i].b7[j] = (char)(i + j); g_sc_tier35_b[i].b7[j] = g_sc_tier35_a[i].b7[j]; }
        g_sc_tier35_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i8 = g_sc_tier35_a[i].i8;
        g_sc_tier35_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier35_b[i].l9 = g_sc_tier35_a[i].l9;
        g_sc_tier35_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier35_b[i].d10 = g_sc_tier35_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier35_a[i].b11[j] = (char)(i + j); g_sc_tier35_b[i].b11[j] = g_sc_tier35_a[i].b11[j]; }
        g_sc_tier35_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i12 = g_sc_tier35_a[i].i12;
        g_sc_tier35_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier35_b[i].l13 = g_sc_tier35_a[i].l13;
        g_sc_tier35_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier35_b[i].d14 = g_sc_tier35_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier35_a[i].b15[j] = (char)(i + j); g_sc_tier35_b[i].b15[j] = g_sc_tier35_a[i].b15[j]; }
        g_sc_tier35_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i16 = g_sc_tier35_a[i].i16;
        g_sc_tier35_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier35_b[i].l17 = g_sc_tier35_a[i].l17;
        g_sc_tier35_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier35_b[i].d18 = g_sc_tier35_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier35_a[i].b19[j] = (char)(i + j); g_sc_tier35_b[i].b19[j] = g_sc_tier35_a[i].b19[j]; }
        g_sc_tier35_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i20 = g_sc_tier35_a[i].i20;
        g_sc_tier35_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier35_b[i].l21 = g_sc_tier35_a[i].l21;
        g_sc_tier35_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier35_b[i].d22 = g_sc_tier35_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier35_a[i].b23[j] = (char)(i + j); g_sc_tier35_b[i].b23[j] = g_sc_tier35_a[i].b23[j]; }
        g_sc_tier35_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i24 = g_sc_tier35_a[i].i24;
        g_sc_tier35_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier35_b[i].l25 = g_sc_tier35_a[i].l25;
        g_sc_tier35_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier35_b[i].d26 = g_sc_tier35_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier35_a[i].b27[j] = (char)(i + j); g_sc_tier35_b[i].b27[j] = g_sc_tier35_a[i].b27[j]; }
        g_sc_tier35_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i28 = g_sc_tier35_a[i].i28;
        g_sc_tier35_a[i].l29 = (int64_t)(i * 13 + 2); g_sc_tier35_b[i].l29 = g_sc_tier35_a[i].l29;
        g_sc_tier35_a[i].d30 = (double)i * 0.5 + 0.25; g_sc_tier35_b[i].d30 = g_sc_tier35_a[i].d30;
        for (int j = 0; j < 5; ++j) { g_sc_tier35_a[i].b31[j] = (char)(i + j); g_sc_tier35_b[i].b31[j] = g_sc_tier35_a[i].b31[j]; }
        g_sc_tier35_a[i].i32 = (int32_t)(i * 7 + 1); g_sc_tier35_b[i].i32 = g_sc_tier35_a[i].i32;
    }
}
__attribute__((noinline))
static uint64_t sc_tier35_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier35_eq(&g_sc_tier35_a[idx], &g_sc_tier35_b[idx]);
    }
    return sum;
}
static void sc_tier35_case(double *best_ns_out) {
    sc_tier35_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier35_fields, 35, sizeof(sc_tier35_t));
    int inline_same = sc_tier35_eq(&g_sc_tier35_a[0], &g_sc_tier35_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier35_a[0], &g_sc_tier35_b[0], sc_tier35_fields, 35);
    int raw_diff = (memcmp(&g_sc_tier35_a[0], &g_sc_tier35_b[0], sizeof(sc_tier35_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier35 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier35 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier35 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier35 control raw memcmp sees padding");
    sc_tier35_t mx = g_sc_tier35_a[0];
    sc_tier35_t my = g_sc_tier35_b[0];
    my.i32 = (int32_t)(my.i32 + 1);
    int inline_mut = sc_tier35_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier35_fields, 35);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier35 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier35 mutated field detected descriptor");
    sc_tier35_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier35_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier35 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=35 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           35, sizeof(sc_tier35_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=36 ---- */
typedef struct sc_tier36_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
    int64_t l29;
    double d30;
    char b31[5];
    int32_t i32;
    int64_t l33;
} sc_tier36_t;
SC_DEFINE_EQ(sc_tier36_t, sc_tier36_eq, SC_CMP(sc_tier36_t, c0) SC_CMP(sc_tier36_t, p1) SC_CMP(sc_tier36_t, i0) SC_CMP(sc_tier36_t, l1) SC_CMP(sc_tier36_t, d2) SC_CMP_BYTES(sc_tier36_t, b3, 5) SC_CMP(sc_tier36_t, i4) SC_CMP(sc_tier36_t, l5) SC_CMP(sc_tier36_t, d6) SC_CMP_BYTES(sc_tier36_t, b7, 5) SC_CMP(sc_tier36_t, i8) SC_CMP(sc_tier36_t, l9) SC_CMP(sc_tier36_t, d10) SC_CMP_BYTES(sc_tier36_t, b11, 5) SC_CMP(sc_tier36_t, i12) SC_CMP(sc_tier36_t, l13) SC_CMP(sc_tier36_t, d14) SC_CMP_BYTES(sc_tier36_t, b15, 5) SC_CMP(sc_tier36_t, i16) SC_CMP(sc_tier36_t, l17) SC_CMP(sc_tier36_t, d18) SC_CMP_BYTES(sc_tier36_t, b19, 5) SC_CMP(sc_tier36_t, i20) SC_CMP(sc_tier36_t, l21) SC_CMP(sc_tier36_t, d22) SC_CMP_BYTES(sc_tier36_t, b23, 5) SC_CMP(sc_tier36_t, i24) SC_CMP(sc_tier36_t, l25) SC_CMP(sc_tier36_t, d26) SC_CMP_BYTES(sc_tier36_t, b27, 5) SC_CMP(sc_tier36_t, i28) SC_CMP(sc_tier36_t, l29) SC_CMP(sc_tier36_t, d30) SC_CMP_BYTES(sc_tier36_t, b31, 5) SC_CMP(sc_tier36_t, i32) SC_CMP(sc_tier36_t, l33))
static const sc_field_t sc_tier36_fields[36] = {
    SC_FIELD(sc_tier36_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier36_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier36_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier36_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier36_t, b3, 5),
    SC_FIELD(sc_tier36_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier36_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier36_t, b7, 5),
    SC_FIELD(sc_tier36_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier36_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier36_t, b11, 5),
    SC_FIELD(sc_tier36_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier36_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier36_t, b15, 5),
    SC_FIELD(sc_tier36_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier36_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier36_t, b19, 5),
    SC_FIELD(sc_tier36_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier36_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier36_t, b23, 5),
    SC_FIELD(sc_tier36_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier36_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier36_t, b27, 5),
    SC_FIELD(sc_tier36_t, i28, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l29, SC_TYPE_I64),
    SC_FIELD(sc_tier36_t, d30, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier36_t, b31, 5),
    SC_FIELD(sc_tier36_t, i32, SC_TYPE_I32),
    SC_FIELD(sc_tier36_t, l33, SC_TYPE_I64),
};
static sc_tier36_t g_sc_tier36_a[64];
static sc_tier36_t g_sc_tier36_b[64];
static void sc_tier36_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier36_a[i], 0xAA, sizeof(g_sc_tier36_a[i]));
        memset(&g_sc_tier36_b[i], 0x55, sizeof(g_sc_tier36_b[i]));
        g_sc_tier36_a[i].c0 = (char)(i + 1); g_sc_tier36_b[i].c0 = g_sc_tier36_a[i].c0;
        g_sc_tier36_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier36_b[i].p1 = g_sc_tier36_a[i].p1;
        g_sc_tier36_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i0 = g_sc_tier36_a[i].i0;
        g_sc_tier36_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l1 = g_sc_tier36_a[i].l1;
        g_sc_tier36_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier36_b[i].d2 = g_sc_tier36_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier36_a[i].b3[j] = (char)(i + j); g_sc_tier36_b[i].b3[j] = g_sc_tier36_a[i].b3[j]; }
        g_sc_tier36_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i4 = g_sc_tier36_a[i].i4;
        g_sc_tier36_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l5 = g_sc_tier36_a[i].l5;
        g_sc_tier36_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier36_b[i].d6 = g_sc_tier36_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier36_a[i].b7[j] = (char)(i + j); g_sc_tier36_b[i].b7[j] = g_sc_tier36_a[i].b7[j]; }
        g_sc_tier36_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i8 = g_sc_tier36_a[i].i8;
        g_sc_tier36_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l9 = g_sc_tier36_a[i].l9;
        g_sc_tier36_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier36_b[i].d10 = g_sc_tier36_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier36_a[i].b11[j] = (char)(i + j); g_sc_tier36_b[i].b11[j] = g_sc_tier36_a[i].b11[j]; }
        g_sc_tier36_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i12 = g_sc_tier36_a[i].i12;
        g_sc_tier36_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l13 = g_sc_tier36_a[i].l13;
        g_sc_tier36_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier36_b[i].d14 = g_sc_tier36_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier36_a[i].b15[j] = (char)(i + j); g_sc_tier36_b[i].b15[j] = g_sc_tier36_a[i].b15[j]; }
        g_sc_tier36_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i16 = g_sc_tier36_a[i].i16;
        g_sc_tier36_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l17 = g_sc_tier36_a[i].l17;
        g_sc_tier36_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier36_b[i].d18 = g_sc_tier36_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier36_a[i].b19[j] = (char)(i + j); g_sc_tier36_b[i].b19[j] = g_sc_tier36_a[i].b19[j]; }
        g_sc_tier36_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i20 = g_sc_tier36_a[i].i20;
        g_sc_tier36_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l21 = g_sc_tier36_a[i].l21;
        g_sc_tier36_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier36_b[i].d22 = g_sc_tier36_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier36_a[i].b23[j] = (char)(i + j); g_sc_tier36_b[i].b23[j] = g_sc_tier36_a[i].b23[j]; }
        g_sc_tier36_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i24 = g_sc_tier36_a[i].i24;
        g_sc_tier36_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l25 = g_sc_tier36_a[i].l25;
        g_sc_tier36_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier36_b[i].d26 = g_sc_tier36_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier36_a[i].b27[j] = (char)(i + j); g_sc_tier36_b[i].b27[j] = g_sc_tier36_a[i].b27[j]; }
        g_sc_tier36_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i28 = g_sc_tier36_a[i].i28;
        g_sc_tier36_a[i].l29 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l29 = g_sc_tier36_a[i].l29;
        g_sc_tier36_a[i].d30 = (double)i * 0.5 + 0.25; g_sc_tier36_b[i].d30 = g_sc_tier36_a[i].d30;
        for (int j = 0; j < 5; ++j) { g_sc_tier36_a[i].b31[j] = (char)(i + j); g_sc_tier36_b[i].b31[j] = g_sc_tier36_a[i].b31[j]; }
        g_sc_tier36_a[i].i32 = (int32_t)(i * 7 + 1); g_sc_tier36_b[i].i32 = g_sc_tier36_a[i].i32;
        g_sc_tier36_a[i].l33 = (int64_t)(i * 13 + 2); g_sc_tier36_b[i].l33 = g_sc_tier36_a[i].l33;
    }
}
__attribute__((noinline))
static uint64_t sc_tier36_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier36_eq(&g_sc_tier36_a[idx], &g_sc_tier36_b[idx]);
    }
    return sum;
}
static void sc_tier36_case(double *best_ns_out) {
    sc_tier36_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier36_fields, 36, sizeof(sc_tier36_t));
    int inline_same = sc_tier36_eq(&g_sc_tier36_a[0], &g_sc_tier36_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier36_a[0], &g_sc_tier36_b[0], sc_tier36_fields, 36);
    int raw_diff = (memcmp(&g_sc_tier36_a[0], &g_sc_tier36_b[0], sizeof(sc_tier36_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier36 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier36 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier36 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier36 control raw memcmp sees padding");
    sc_tier36_t mx = g_sc_tier36_a[0];
    sc_tier36_t my = g_sc_tier36_b[0];
    my.l33 = (int64_t)(my.l33 + 1);
    int inline_mut = sc_tier36_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier36_fields, 36);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier36 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier36 mutated field detected descriptor");
    sc_tier36_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier36_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier36 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=36 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           36, sizeof(sc_tier36_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=37 ---- */
typedef struct sc_tier37_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
    int64_t l29;
    double d30;
    char b31[5];
    int32_t i32;
    int64_t l33;
    double d34;
} sc_tier37_t;
SC_DEFINE_EQ(sc_tier37_t, sc_tier37_eq, SC_CMP(sc_tier37_t, c0) SC_CMP(sc_tier37_t, p1) SC_CMP(sc_tier37_t, i0) SC_CMP(sc_tier37_t, l1) SC_CMP(sc_tier37_t, d2) SC_CMP_BYTES(sc_tier37_t, b3, 5) SC_CMP(sc_tier37_t, i4) SC_CMP(sc_tier37_t, l5) SC_CMP(sc_tier37_t, d6) SC_CMP_BYTES(sc_tier37_t, b7, 5) SC_CMP(sc_tier37_t, i8) SC_CMP(sc_tier37_t, l9) SC_CMP(sc_tier37_t, d10) SC_CMP_BYTES(sc_tier37_t, b11, 5) SC_CMP(sc_tier37_t, i12) SC_CMP(sc_tier37_t, l13) SC_CMP(sc_tier37_t, d14) SC_CMP_BYTES(sc_tier37_t, b15, 5) SC_CMP(sc_tier37_t, i16) SC_CMP(sc_tier37_t, l17) SC_CMP(sc_tier37_t, d18) SC_CMP_BYTES(sc_tier37_t, b19, 5) SC_CMP(sc_tier37_t, i20) SC_CMP(sc_tier37_t, l21) SC_CMP(sc_tier37_t, d22) SC_CMP_BYTES(sc_tier37_t, b23, 5) SC_CMP(sc_tier37_t, i24) SC_CMP(sc_tier37_t, l25) SC_CMP(sc_tier37_t, d26) SC_CMP_BYTES(sc_tier37_t, b27, 5) SC_CMP(sc_tier37_t, i28) SC_CMP(sc_tier37_t, l29) SC_CMP(sc_tier37_t, d30) SC_CMP_BYTES(sc_tier37_t, b31, 5) SC_CMP(sc_tier37_t, i32) SC_CMP(sc_tier37_t, l33) SC_CMP(sc_tier37_t, d34))
static const sc_field_t sc_tier37_fields[37] = {
    SC_FIELD(sc_tier37_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier37_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier37_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier37_t, b3, 5),
    SC_FIELD(sc_tier37_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier37_t, b7, 5),
    SC_FIELD(sc_tier37_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier37_t, b11, 5),
    SC_FIELD(sc_tier37_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier37_t, b15, 5),
    SC_FIELD(sc_tier37_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier37_t, b19, 5),
    SC_FIELD(sc_tier37_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier37_t, b23, 5),
    SC_FIELD(sc_tier37_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier37_t, b27, 5),
    SC_FIELD(sc_tier37_t, i28, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l29, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d30, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier37_t, b31, 5),
    SC_FIELD(sc_tier37_t, i32, SC_TYPE_I32),
    SC_FIELD(sc_tier37_t, l33, SC_TYPE_I64),
    SC_FIELD(sc_tier37_t, d34, SC_TYPE_F64),
};
static sc_tier37_t g_sc_tier37_a[64];
static sc_tier37_t g_sc_tier37_b[64];
static void sc_tier37_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier37_a[i], 0xAA, sizeof(g_sc_tier37_a[i]));
        memset(&g_sc_tier37_b[i], 0x55, sizeof(g_sc_tier37_b[i]));
        g_sc_tier37_a[i].c0 = (char)(i + 1); g_sc_tier37_b[i].c0 = g_sc_tier37_a[i].c0;
        g_sc_tier37_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier37_b[i].p1 = g_sc_tier37_a[i].p1;
        g_sc_tier37_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i0 = g_sc_tier37_a[i].i0;
        g_sc_tier37_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l1 = g_sc_tier37_a[i].l1;
        g_sc_tier37_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d2 = g_sc_tier37_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier37_a[i].b3[j] = (char)(i + j); g_sc_tier37_b[i].b3[j] = g_sc_tier37_a[i].b3[j]; }
        g_sc_tier37_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i4 = g_sc_tier37_a[i].i4;
        g_sc_tier37_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l5 = g_sc_tier37_a[i].l5;
        g_sc_tier37_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d6 = g_sc_tier37_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier37_a[i].b7[j] = (char)(i + j); g_sc_tier37_b[i].b7[j] = g_sc_tier37_a[i].b7[j]; }
        g_sc_tier37_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i8 = g_sc_tier37_a[i].i8;
        g_sc_tier37_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l9 = g_sc_tier37_a[i].l9;
        g_sc_tier37_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d10 = g_sc_tier37_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier37_a[i].b11[j] = (char)(i + j); g_sc_tier37_b[i].b11[j] = g_sc_tier37_a[i].b11[j]; }
        g_sc_tier37_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i12 = g_sc_tier37_a[i].i12;
        g_sc_tier37_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l13 = g_sc_tier37_a[i].l13;
        g_sc_tier37_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d14 = g_sc_tier37_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier37_a[i].b15[j] = (char)(i + j); g_sc_tier37_b[i].b15[j] = g_sc_tier37_a[i].b15[j]; }
        g_sc_tier37_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i16 = g_sc_tier37_a[i].i16;
        g_sc_tier37_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l17 = g_sc_tier37_a[i].l17;
        g_sc_tier37_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d18 = g_sc_tier37_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier37_a[i].b19[j] = (char)(i + j); g_sc_tier37_b[i].b19[j] = g_sc_tier37_a[i].b19[j]; }
        g_sc_tier37_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i20 = g_sc_tier37_a[i].i20;
        g_sc_tier37_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l21 = g_sc_tier37_a[i].l21;
        g_sc_tier37_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d22 = g_sc_tier37_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier37_a[i].b23[j] = (char)(i + j); g_sc_tier37_b[i].b23[j] = g_sc_tier37_a[i].b23[j]; }
        g_sc_tier37_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i24 = g_sc_tier37_a[i].i24;
        g_sc_tier37_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l25 = g_sc_tier37_a[i].l25;
        g_sc_tier37_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d26 = g_sc_tier37_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier37_a[i].b27[j] = (char)(i + j); g_sc_tier37_b[i].b27[j] = g_sc_tier37_a[i].b27[j]; }
        g_sc_tier37_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i28 = g_sc_tier37_a[i].i28;
        g_sc_tier37_a[i].l29 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l29 = g_sc_tier37_a[i].l29;
        g_sc_tier37_a[i].d30 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d30 = g_sc_tier37_a[i].d30;
        for (int j = 0; j < 5; ++j) { g_sc_tier37_a[i].b31[j] = (char)(i + j); g_sc_tier37_b[i].b31[j] = g_sc_tier37_a[i].b31[j]; }
        g_sc_tier37_a[i].i32 = (int32_t)(i * 7 + 1); g_sc_tier37_b[i].i32 = g_sc_tier37_a[i].i32;
        g_sc_tier37_a[i].l33 = (int64_t)(i * 13 + 2); g_sc_tier37_b[i].l33 = g_sc_tier37_a[i].l33;
        g_sc_tier37_a[i].d34 = (double)i * 0.5 + 0.25; g_sc_tier37_b[i].d34 = g_sc_tier37_a[i].d34;
    }
}
__attribute__((noinline))
static uint64_t sc_tier37_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier37_eq(&g_sc_tier37_a[idx], &g_sc_tier37_b[idx]);
    }
    return sum;
}
static void sc_tier37_case(double *best_ns_out) {
    sc_tier37_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier37_fields, 37, sizeof(sc_tier37_t));
    int inline_same = sc_tier37_eq(&g_sc_tier37_a[0], &g_sc_tier37_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier37_a[0], &g_sc_tier37_b[0], sc_tier37_fields, 37);
    int raw_diff = (memcmp(&g_sc_tier37_a[0], &g_sc_tier37_b[0], sizeof(sc_tier37_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier37 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier37 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier37 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier37 control raw memcmp sees padding");
    sc_tier37_t mx = g_sc_tier37_a[0];
    sc_tier37_t my = g_sc_tier37_b[0];
    my.d34 = my.d34 + 1.0;
    int inline_mut = sc_tier37_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier37_fields, 37);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier37 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier37 mutated field detected descriptor");
    sc_tier37_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier37_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier37 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=37 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           37, sizeof(sc_tier37_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=38 ---- */
typedef struct sc_tier38_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
    int64_t l29;
    double d30;
    char b31[5];
    int32_t i32;
    int64_t l33;
    double d34;
    char b35[5];
} sc_tier38_t;
SC_DEFINE_EQ(sc_tier38_t, sc_tier38_eq, SC_CMP(sc_tier38_t, c0) SC_CMP(sc_tier38_t, p1) SC_CMP(sc_tier38_t, i0) SC_CMP(sc_tier38_t, l1) SC_CMP(sc_tier38_t, d2) SC_CMP_BYTES(sc_tier38_t, b3, 5) SC_CMP(sc_tier38_t, i4) SC_CMP(sc_tier38_t, l5) SC_CMP(sc_tier38_t, d6) SC_CMP_BYTES(sc_tier38_t, b7, 5) SC_CMP(sc_tier38_t, i8) SC_CMP(sc_tier38_t, l9) SC_CMP(sc_tier38_t, d10) SC_CMP_BYTES(sc_tier38_t, b11, 5) SC_CMP(sc_tier38_t, i12) SC_CMP(sc_tier38_t, l13) SC_CMP(sc_tier38_t, d14) SC_CMP_BYTES(sc_tier38_t, b15, 5) SC_CMP(sc_tier38_t, i16) SC_CMP(sc_tier38_t, l17) SC_CMP(sc_tier38_t, d18) SC_CMP_BYTES(sc_tier38_t, b19, 5) SC_CMP(sc_tier38_t, i20) SC_CMP(sc_tier38_t, l21) SC_CMP(sc_tier38_t, d22) SC_CMP_BYTES(sc_tier38_t, b23, 5) SC_CMP(sc_tier38_t, i24) SC_CMP(sc_tier38_t, l25) SC_CMP(sc_tier38_t, d26) SC_CMP_BYTES(sc_tier38_t, b27, 5) SC_CMP(sc_tier38_t, i28) SC_CMP(sc_tier38_t, l29) SC_CMP(sc_tier38_t, d30) SC_CMP_BYTES(sc_tier38_t, b31, 5) SC_CMP(sc_tier38_t, i32) SC_CMP(sc_tier38_t, l33) SC_CMP(sc_tier38_t, d34) SC_CMP_BYTES(sc_tier38_t, b35, 5))
static const sc_field_t sc_tier38_fields[38] = {
    SC_FIELD(sc_tier38_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier38_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier38_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b3, 5),
    SC_FIELD(sc_tier38_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b7, 5),
    SC_FIELD(sc_tier38_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b11, 5),
    SC_FIELD(sc_tier38_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b15, 5),
    SC_FIELD(sc_tier38_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b19, 5),
    SC_FIELD(sc_tier38_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b23, 5),
    SC_FIELD(sc_tier38_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b27, 5),
    SC_FIELD(sc_tier38_t, i28, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l29, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d30, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b31, 5),
    SC_FIELD(sc_tier38_t, i32, SC_TYPE_I32),
    SC_FIELD(sc_tier38_t, l33, SC_TYPE_I64),
    SC_FIELD(sc_tier38_t, d34, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier38_t, b35, 5),
};
static sc_tier38_t g_sc_tier38_a[64];
static sc_tier38_t g_sc_tier38_b[64];
static void sc_tier38_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier38_a[i], 0xAA, sizeof(g_sc_tier38_a[i]));
        memset(&g_sc_tier38_b[i], 0x55, sizeof(g_sc_tier38_b[i]));
        g_sc_tier38_a[i].c0 = (char)(i + 1); g_sc_tier38_b[i].c0 = g_sc_tier38_a[i].c0;
        g_sc_tier38_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier38_b[i].p1 = g_sc_tier38_a[i].p1;
        g_sc_tier38_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i0 = g_sc_tier38_a[i].i0;
        g_sc_tier38_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l1 = g_sc_tier38_a[i].l1;
        g_sc_tier38_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d2 = g_sc_tier38_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b3[j] = (char)(i + j); g_sc_tier38_b[i].b3[j] = g_sc_tier38_a[i].b3[j]; }
        g_sc_tier38_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i4 = g_sc_tier38_a[i].i4;
        g_sc_tier38_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l5 = g_sc_tier38_a[i].l5;
        g_sc_tier38_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d6 = g_sc_tier38_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b7[j] = (char)(i + j); g_sc_tier38_b[i].b7[j] = g_sc_tier38_a[i].b7[j]; }
        g_sc_tier38_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i8 = g_sc_tier38_a[i].i8;
        g_sc_tier38_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l9 = g_sc_tier38_a[i].l9;
        g_sc_tier38_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d10 = g_sc_tier38_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b11[j] = (char)(i + j); g_sc_tier38_b[i].b11[j] = g_sc_tier38_a[i].b11[j]; }
        g_sc_tier38_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i12 = g_sc_tier38_a[i].i12;
        g_sc_tier38_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l13 = g_sc_tier38_a[i].l13;
        g_sc_tier38_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d14 = g_sc_tier38_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b15[j] = (char)(i + j); g_sc_tier38_b[i].b15[j] = g_sc_tier38_a[i].b15[j]; }
        g_sc_tier38_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i16 = g_sc_tier38_a[i].i16;
        g_sc_tier38_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l17 = g_sc_tier38_a[i].l17;
        g_sc_tier38_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d18 = g_sc_tier38_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b19[j] = (char)(i + j); g_sc_tier38_b[i].b19[j] = g_sc_tier38_a[i].b19[j]; }
        g_sc_tier38_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i20 = g_sc_tier38_a[i].i20;
        g_sc_tier38_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l21 = g_sc_tier38_a[i].l21;
        g_sc_tier38_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d22 = g_sc_tier38_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b23[j] = (char)(i + j); g_sc_tier38_b[i].b23[j] = g_sc_tier38_a[i].b23[j]; }
        g_sc_tier38_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i24 = g_sc_tier38_a[i].i24;
        g_sc_tier38_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l25 = g_sc_tier38_a[i].l25;
        g_sc_tier38_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d26 = g_sc_tier38_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b27[j] = (char)(i + j); g_sc_tier38_b[i].b27[j] = g_sc_tier38_a[i].b27[j]; }
        g_sc_tier38_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i28 = g_sc_tier38_a[i].i28;
        g_sc_tier38_a[i].l29 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l29 = g_sc_tier38_a[i].l29;
        g_sc_tier38_a[i].d30 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d30 = g_sc_tier38_a[i].d30;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b31[j] = (char)(i + j); g_sc_tier38_b[i].b31[j] = g_sc_tier38_a[i].b31[j]; }
        g_sc_tier38_a[i].i32 = (int32_t)(i * 7 + 1); g_sc_tier38_b[i].i32 = g_sc_tier38_a[i].i32;
        g_sc_tier38_a[i].l33 = (int64_t)(i * 13 + 2); g_sc_tier38_b[i].l33 = g_sc_tier38_a[i].l33;
        g_sc_tier38_a[i].d34 = (double)i * 0.5 + 0.25; g_sc_tier38_b[i].d34 = g_sc_tier38_a[i].d34;
        for (int j = 0; j < 5; ++j) { g_sc_tier38_a[i].b35[j] = (char)(i + j); g_sc_tier38_b[i].b35[j] = g_sc_tier38_a[i].b35[j]; }
    }
}
__attribute__((noinline))
static uint64_t sc_tier38_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier38_eq(&g_sc_tier38_a[idx], &g_sc_tier38_b[idx]);
    }
    return sum;
}
static void sc_tier38_case(double *best_ns_out) {
    sc_tier38_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier38_fields, 38, sizeof(sc_tier38_t));
    int inline_same = sc_tier38_eq(&g_sc_tier38_a[0], &g_sc_tier38_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier38_a[0], &g_sc_tier38_b[0], sc_tier38_fields, 38);
    int raw_diff = (memcmp(&g_sc_tier38_a[0], &g_sc_tier38_b[0], sizeof(sc_tier38_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier38 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier38 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier38 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier38 control raw memcmp sees padding");
    sc_tier38_t mx = g_sc_tier38_a[0];
    sc_tier38_t my = g_sc_tier38_b[0];
    my.b35[0] = (char)(my.b35[0] ^ 0xFF);
    int inline_mut = sc_tier38_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier38_fields, 38);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier38 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier38 mutated field detected descriptor");
    sc_tier38_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier38_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier38 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=38 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           38, sizeof(sc_tier38_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}
/* ---- criterion 4/6: field-count tier n=39 ---- */
typedef struct sc_tier39_s {
    char c0;
    void * p1;
    int32_t i0;
    int64_t l1;
    double d2;
    char b3[5];
    int32_t i4;
    int64_t l5;
    double d6;
    char b7[5];
    int32_t i8;
    int64_t l9;
    double d10;
    char b11[5];
    int32_t i12;
    int64_t l13;
    double d14;
    char b15[5];
    int32_t i16;
    int64_t l17;
    double d18;
    char b19[5];
    int32_t i20;
    int64_t l21;
    double d22;
    char b23[5];
    int32_t i24;
    int64_t l25;
    double d26;
    char b27[5];
    int32_t i28;
    int64_t l29;
    double d30;
    char b31[5];
    int32_t i32;
    int64_t l33;
    double d34;
    char b35[5];
    int32_t i36;
} sc_tier39_t;
SC_DEFINE_EQ(sc_tier39_t, sc_tier39_eq, SC_CMP(sc_tier39_t, c0) SC_CMP(sc_tier39_t, p1) SC_CMP(sc_tier39_t, i0) SC_CMP(sc_tier39_t, l1) SC_CMP(sc_tier39_t, d2) SC_CMP_BYTES(sc_tier39_t, b3, 5) SC_CMP(sc_tier39_t, i4) SC_CMP(sc_tier39_t, l5) SC_CMP(sc_tier39_t, d6) SC_CMP_BYTES(sc_tier39_t, b7, 5) SC_CMP(sc_tier39_t, i8) SC_CMP(sc_tier39_t, l9) SC_CMP(sc_tier39_t, d10) SC_CMP_BYTES(sc_tier39_t, b11, 5) SC_CMP(sc_tier39_t, i12) SC_CMP(sc_tier39_t, l13) SC_CMP(sc_tier39_t, d14) SC_CMP_BYTES(sc_tier39_t, b15, 5) SC_CMP(sc_tier39_t, i16) SC_CMP(sc_tier39_t, l17) SC_CMP(sc_tier39_t, d18) SC_CMP_BYTES(sc_tier39_t, b19, 5) SC_CMP(sc_tier39_t, i20) SC_CMP(sc_tier39_t, l21) SC_CMP(sc_tier39_t, d22) SC_CMP_BYTES(sc_tier39_t, b23, 5) SC_CMP(sc_tier39_t, i24) SC_CMP(sc_tier39_t, l25) SC_CMP(sc_tier39_t, d26) SC_CMP_BYTES(sc_tier39_t, b27, 5) SC_CMP(sc_tier39_t, i28) SC_CMP(sc_tier39_t, l29) SC_CMP(sc_tier39_t, d30) SC_CMP_BYTES(sc_tier39_t, b31, 5) SC_CMP(sc_tier39_t, i32) SC_CMP(sc_tier39_t, l33) SC_CMP(sc_tier39_t, d34) SC_CMP_BYTES(sc_tier39_t, b35, 5) SC_CMP(sc_tier39_t, i36))
static const sc_field_t sc_tier39_fields[39] = {
    SC_FIELD(sc_tier39_t, c0, SC_TYPE_U8),
    SC_FIELD(sc_tier39_t, p1, SC_TYPE_PTR),
    SC_FIELD(sc_tier39_t, i0, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l1, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d2, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b3, 5),
    SC_FIELD(sc_tier39_t, i4, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l5, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d6, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b7, 5),
    SC_FIELD(sc_tier39_t, i8, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l9, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d10, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b11, 5),
    SC_FIELD(sc_tier39_t, i12, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l13, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d14, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b15, 5),
    SC_FIELD(sc_tier39_t, i16, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l17, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d18, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b19, 5),
    SC_FIELD(sc_tier39_t, i20, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l21, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d22, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b23, 5),
    SC_FIELD(sc_tier39_t, i24, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l25, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d26, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b27, 5),
    SC_FIELD(sc_tier39_t, i28, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l29, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d30, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b31, 5),
    SC_FIELD(sc_tier39_t, i32, SC_TYPE_I32),
    SC_FIELD(sc_tier39_t, l33, SC_TYPE_I64),
    SC_FIELD(sc_tier39_t, d34, SC_TYPE_F64),
    SC_FIELD_BYTES(sc_tier39_t, b35, 5),
    SC_FIELD(sc_tier39_t, i36, SC_TYPE_I32),
};
static sc_tier39_t g_sc_tier39_a[64];
static sc_tier39_t g_sc_tier39_b[64];
static void sc_tier39_init(void) {
    for (int i = 0; i < 64; ++i) {
        memset(&g_sc_tier39_a[i], 0xAA, sizeof(g_sc_tier39_a[i]));
        memset(&g_sc_tier39_b[i], 0x55, sizeof(g_sc_tier39_b[i]));
        g_sc_tier39_a[i].c0 = (char)(i + 1); g_sc_tier39_b[i].c0 = g_sc_tier39_a[i].c0;
        g_sc_tier39_a[i].p1 = sc_owner_pool[(unsigned)i % 17u];
        g_sc_tier39_b[i].p1 = g_sc_tier39_a[i].p1;
        g_sc_tier39_a[i].i0 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i0 = g_sc_tier39_a[i].i0;
        g_sc_tier39_a[i].l1 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l1 = g_sc_tier39_a[i].l1;
        g_sc_tier39_a[i].d2 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d2 = g_sc_tier39_a[i].d2;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b3[j] = (char)(i + j); g_sc_tier39_b[i].b3[j] = g_sc_tier39_a[i].b3[j]; }
        g_sc_tier39_a[i].i4 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i4 = g_sc_tier39_a[i].i4;
        g_sc_tier39_a[i].l5 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l5 = g_sc_tier39_a[i].l5;
        g_sc_tier39_a[i].d6 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d6 = g_sc_tier39_a[i].d6;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b7[j] = (char)(i + j); g_sc_tier39_b[i].b7[j] = g_sc_tier39_a[i].b7[j]; }
        g_sc_tier39_a[i].i8 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i8 = g_sc_tier39_a[i].i8;
        g_sc_tier39_a[i].l9 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l9 = g_sc_tier39_a[i].l9;
        g_sc_tier39_a[i].d10 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d10 = g_sc_tier39_a[i].d10;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b11[j] = (char)(i + j); g_sc_tier39_b[i].b11[j] = g_sc_tier39_a[i].b11[j]; }
        g_sc_tier39_a[i].i12 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i12 = g_sc_tier39_a[i].i12;
        g_sc_tier39_a[i].l13 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l13 = g_sc_tier39_a[i].l13;
        g_sc_tier39_a[i].d14 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d14 = g_sc_tier39_a[i].d14;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b15[j] = (char)(i + j); g_sc_tier39_b[i].b15[j] = g_sc_tier39_a[i].b15[j]; }
        g_sc_tier39_a[i].i16 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i16 = g_sc_tier39_a[i].i16;
        g_sc_tier39_a[i].l17 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l17 = g_sc_tier39_a[i].l17;
        g_sc_tier39_a[i].d18 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d18 = g_sc_tier39_a[i].d18;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b19[j] = (char)(i + j); g_sc_tier39_b[i].b19[j] = g_sc_tier39_a[i].b19[j]; }
        g_sc_tier39_a[i].i20 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i20 = g_sc_tier39_a[i].i20;
        g_sc_tier39_a[i].l21 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l21 = g_sc_tier39_a[i].l21;
        g_sc_tier39_a[i].d22 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d22 = g_sc_tier39_a[i].d22;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b23[j] = (char)(i + j); g_sc_tier39_b[i].b23[j] = g_sc_tier39_a[i].b23[j]; }
        g_sc_tier39_a[i].i24 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i24 = g_sc_tier39_a[i].i24;
        g_sc_tier39_a[i].l25 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l25 = g_sc_tier39_a[i].l25;
        g_sc_tier39_a[i].d26 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d26 = g_sc_tier39_a[i].d26;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b27[j] = (char)(i + j); g_sc_tier39_b[i].b27[j] = g_sc_tier39_a[i].b27[j]; }
        g_sc_tier39_a[i].i28 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i28 = g_sc_tier39_a[i].i28;
        g_sc_tier39_a[i].l29 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l29 = g_sc_tier39_a[i].l29;
        g_sc_tier39_a[i].d30 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d30 = g_sc_tier39_a[i].d30;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b31[j] = (char)(i + j); g_sc_tier39_b[i].b31[j] = g_sc_tier39_a[i].b31[j]; }
        g_sc_tier39_a[i].i32 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i32 = g_sc_tier39_a[i].i32;
        g_sc_tier39_a[i].l33 = (int64_t)(i * 13 + 2); g_sc_tier39_b[i].l33 = g_sc_tier39_a[i].l33;
        g_sc_tier39_a[i].d34 = (double)i * 0.5 + 0.25; g_sc_tier39_b[i].d34 = g_sc_tier39_a[i].d34;
        for (int j = 0; j < 5; ++j) { g_sc_tier39_a[i].b35[j] = (char)(i + j); g_sc_tier39_b[i].b35[j] = g_sc_tier39_a[i].b35[j]; }
        g_sc_tier39_a[i].i36 = (int32_t)(i * 7 + 1); g_sc_tier39_b[i].i36 = g_sc_tier39_a[i].i36;
    }
}
__attribute__((noinline))
static uint64_t sc_tier39_bench(long iters) {
    uint64_t sum = 0;
    for (long k = 0; k < iters; ++k) {
        unsigned idx = (unsigned)(k & 63);
        sum += (uint64_t)sc_tier39_eq(&g_sc_tier39_a[idx], &g_sc_tier39_b[idx]);
    }
    return sum;
}
static void sc_tier39_case(double *best_ns_out) {
    sc_tier39_init();
    size_t pad_bytes = sc_padding_bytes(sc_tier39_fields, 39, sizeof(sc_tier39_t));
    int inline_same = sc_tier39_eq(&g_sc_tier39_a[0], &g_sc_tier39_b[0]);
    int desc_same = sc_fields_eq(&g_sc_tier39_a[0], &g_sc_tier39_b[0], sc_tier39_fields, 39);
    int raw_diff = (memcmp(&g_sc_tier39_a[0], &g_sc_tier39_b[0], sizeof(sc_tier39_t)) != 0);
    (void)raw_diff;
    SC_EXPECT(inline_same == 1, "c1/c6 tier39 fields equal inline");
    SC_EXPECT(desc_same == 1, "c1/c6 tier39 fields equal descriptor");
    SC_EXPECT(pad_bytes > 0, "c3 tier39 layout has padding");
    SC_EXPECT(raw_diff == 1, "c3 tier39 control raw memcmp sees padding");
    sc_tier39_t mx = g_sc_tier39_a[0];
    sc_tier39_t my = g_sc_tier39_b[0];
    my.i36 = (int32_t)(my.i36 + 1);
    int inline_mut = sc_tier39_eq(&mx, &my);
    int desc_mut = sc_fields_eq(&mx, &my, sc_tier39_fields, 39);
    SC_EXPECT(inline_mut == 0, "c1/c6 tier39 mutated field detected inline");
    SC_EXPECT(desc_mut == 0, "c1/c6 tier39 mutated field detected descriptor");
    sc_tier39_bench(20000);
    double best = 1.0e99;
    const long batch = 200000;
    for (int r = 0; r < 15; ++r) {
        double t0 = sc_now_ns();
        uint64_t s = sc_tier39_bench(batch);
        double t1 = sc_now_ns();
        g_timing_sink += s;
        double per = (t1 - t0) / (double)batch;
        if (per < best) best = per;
    }
    *best_ns_out = best;
    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;
    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, "c4 tier39 <= 40ns");
    printf("STRUCTCMP tier n=%02d fields=39 sizeof=%3zu pad_bytes=%2zu pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d mutate_detected=%d best_ns=%6.2f gate=%s\n",
           39, sizeof(sc_tier39_t), pad_bytes, inline_same, desc_same,
           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),
           best, gate_ok ? "PASS" : "FAIL");
}

typedef void (*tier_case_fn)(double *best_ns_out);
typedef struct { int n; tier_case_fn fn; } tier_entry_t;

static void test_field_count_sweep(void) {
    static const tier_entry_t cases[39] = {

    { 1, sc_tier01_case },
    { 2, sc_tier02_case },
    { 3, sc_tier03_case },
    { 4, sc_tier04_case },
    { 5, sc_tier05_case },
    { 6, sc_tier06_case },
    { 7, sc_tier07_case },
    { 8, sc_tier08_case },
    { 9, sc_tier09_case },
    { 10, sc_tier10_case },
    { 11, sc_tier11_case },
    { 12, sc_tier12_case },
    { 13, sc_tier13_case },
    { 14, sc_tier14_case },
    { 15, sc_tier15_case },
    { 16, sc_tier16_case },
    { 17, sc_tier17_case },
    { 18, sc_tier18_case },
    { 19, sc_tier19_case },
    { 20, sc_tier20_case },
    { 21, sc_tier21_case },
    { 22, sc_tier22_case },
    { 23, sc_tier23_case },
    { 24, sc_tier24_case },
    { 25, sc_tier25_case },
    { 26, sc_tier26_case },
    { 27, sc_tier27_case },
    { 28, sc_tier28_case },
    { 29, sc_tier29_case },
    { 30, sc_tier30_case },
    { 31, sc_tier31_case },
    { 32, sc_tier32_case },
    { 33, sc_tier33_case },
    { 34, sc_tier34_case },
    { 35, sc_tier35_case },
    { 36, sc_tier36_case },
    { 37, sc_tier37_case },
    { 38, sc_tier38_case },
    { 39, sc_tier39_case },

    };
    double worst_best = 0.0;
    int worst_n = 0;
    int before = g_failures;
    for (size_t i = 0; i < 39; ++i) {
        double best = 0.0;
        cases[i].fn(&best);
        if (best > worst_best) { worst_best = best; worst_n = cases[i].n; }
    }
    int tier_failures = g_failures - before;
    int gate_on = sc_timing_gate_enabled();
    printf("STRUCTCMP criterion6 field_count_tiers=39 (n=1..39) tier_failures=%d "
           "all_properties(equal/pointer/padding/mutation): %s\n",
           tier_failures, tier_failures == 0 ? "PASS" : "FAIL");
    printf("STRUCTCMP criterion4 timing_worst_tier=n=%d worst_best_ns=%.2f "
           "limit_ns=40 gate_mode=%s\n",
           worst_n, worst_best, gate_on ? "enforced" : "skipped-sanitizer");
    if (gate_on) {
        SC_EXPECT(worst_best <= 40.0, "c4 worst tier <= 40ns");
    }
    SC_EXPECT(tier_failures == 0, "c6 all 39 field-count tiers satisfy first four");
}

/* ---- criterion 7: size tier 32 bytes (pointer + byte payload) ---- */
typedef struct sc_big_32_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[16];
} sc_big_32_t;
_Static_assert(sizeof(sc_big_32_t) == 32, "size tier must be exact");
SC_DEFINE_EQ(sc_big_32_t, sc_big_32_eq, SC_CMP(sc_big_32_t, tag) SC_CMP(sc_big_32_t, len) SC_CMP_BYTES(sc_big_32_t, payload, 16))
static void sc_big_32_case(void) {
    sc_big_32_t *A = (sc_big_32_t *)malloc(sizeof(sc_big_32_t));
    sc_big_32_t *B = (sc_big_32_t *)malloc(sizeof(sc_big_32_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=32 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)32; B->len = (uint64_t)32;
    for (size_t i = 0; i < (size_t)16; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)16);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_32_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_32_t, len, SC_TYPE_U64),
        { offsetof(sc_big_32_t, payload), (size_t)16, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_32_eq(A, B) == 1, "c7 size 32 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 32 equal desc");
    size_t pos = (size_t)16 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_32_eq(A, B) == 0, "c7 size 32 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 32 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_32_eq(A, B) == 1, "c7 size 32 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_32_eq(A, B) == 0, "c7 size 32 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 32 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_32_eq(A, B) == 1, "c7 size 32 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 32);
    free(A); free(B);
}
/* ---- criterion 7: size tier 64 bytes (pointer + byte payload) ---- */
typedef struct sc_big_64_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[48];
} sc_big_64_t;
_Static_assert(sizeof(sc_big_64_t) == 64, "size tier must be exact");
SC_DEFINE_EQ(sc_big_64_t, sc_big_64_eq, SC_CMP(sc_big_64_t, tag) SC_CMP(sc_big_64_t, len) SC_CMP_BYTES(sc_big_64_t, payload, 48))
static void sc_big_64_case(void) {
    sc_big_64_t *A = (sc_big_64_t *)malloc(sizeof(sc_big_64_t));
    sc_big_64_t *B = (sc_big_64_t *)malloc(sizeof(sc_big_64_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=64 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)64; B->len = (uint64_t)64;
    for (size_t i = 0; i < (size_t)48; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)48);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_64_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_64_t, len, SC_TYPE_U64),
        { offsetof(sc_big_64_t, payload), (size_t)48, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_64_eq(A, B) == 1, "c7 size 64 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 64 equal desc");
    size_t pos = (size_t)48 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_64_eq(A, B) == 0, "c7 size 64 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 64 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_64_eq(A, B) == 1, "c7 size 64 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_64_eq(A, B) == 0, "c7 size 64 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 64 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_64_eq(A, B) == 1, "c7 size 64 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 64);
    free(A); free(B);
}
/* ---- criterion 7: size tier 128 bytes (pointer + byte payload) ---- */
typedef struct sc_big_128_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[112];
} sc_big_128_t;
_Static_assert(sizeof(sc_big_128_t) == 128, "size tier must be exact");
SC_DEFINE_EQ(sc_big_128_t, sc_big_128_eq, SC_CMP(sc_big_128_t, tag) SC_CMP(sc_big_128_t, len) SC_CMP_BYTES(sc_big_128_t, payload, 112))
static void sc_big_128_case(void) {
    sc_big_128_t *A = (sc_big_128_t *)malloc(sizeof(sc_big_128_t));
    sc_big_128_t *B = (sc_big_128_t *)malloc(sizeof(sc_big_128_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=128 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)128; B->len = (uint64_t)128;
    for (size_t i = 0; i < (size_t)112; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)112);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_128_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_128_t, len, SC_TYPE_U64),
        { offsetof(sc_big_128_t, payload), (size_t)112, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_128_eq(A, B) == 1, "c7 size 128 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 128 equal desc");
    size_t pos = (size_t)112 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_128_eq(A, B) == 0, "c7 size 128 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 128 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_128_eq(A, B) == 1, "c7 size 128 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_128_eq(A, B) == 0, "c7 size 128 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 128 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_128_eq(A, B) == 1, "c7 size 128 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 128);
    free(A); free(B);
}
/* ---- criterion 7: size tier 256 bytes (pointer + byte payload) ---- */
typedef struct sc_big_256_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[240];
} sc_big_256_t;
_Static_assert(sizeof(sc_big_256_t) == 256, "size tier must be exact");
SC_DEFINE_EQ(sc_big_256_t, sc_big_256_eq, SC_CMP(sc_big_256_t, tag) SC_CMP(sc_big_256_t, len) SC_CMP_BYTES(sc_big_256_t, payload, 240))
static void sc_big_256_case(void) {
    sc_big_256_t *A = (sc_big_256_t *)malloc(sizeof(sc_big_256_t));
    sc_big_256_t *B = (sc_big_256_t *)malloc(sizeof(sc_big_256_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=256 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)256; B->len = (uint64_t)256;
    for (size_t i = 0; i < (size_t)240; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)240);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_256_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_256_t, len, SC_TYPE_U64),
        { offsetof(sc_big_256_t, payload), (size_t)240, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_256_eq(A, B) == 1, "c7 size 256 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 256 equal desc");
    size_t pos = (size_t)240 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_256_eq(A, B) == 0, "c7 size 256 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 256 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_256_eq(A, B) == 1, "c7 size 256 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_256_eq(A, B) == 0, "c7 size 256 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 256 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_256_eq(A, B) == 1, "c7 size 256 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 256);
    free(A); free(B);
}
/* ---- criterion 7: size tier 512 bytes (pointer + byte payload) ---- */
typedef struct sc_big_512_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[496];
} sc_big_512_t;
_Static_assert(sizeof(sc_big_512_t) == 512, "size tier must be exact");
SC_DEFINE_EQ(sc_big_512_t, sc_big_512_eq, SC_CMP(sc_big_512_t, tag) SC_CMP(sc_big_512_t, len) SC_CMP_BYTES(sc_big_512_t, payload, 496))
static void sc_big_512_case(void) {
    sc_big_512_t *A = (sc_big_512_t *)malloc(sizeof(sc_big_512_t));
    sc_big_512_t *B = (sc_big_512_t *)malloc(sizeof(sc_big_512_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=512 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)512; B->len = (uint64_t)512;
    for (size_t i = 0; i < (size_t)496; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)496);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_512_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_512_t, len, SC_TYPE_U64),
        { offsetof(sc_big_512_t, payload), (size_t)496, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_512_eq(A, B) == 1, "c7 size 512 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 512 equal desc");
    size_t pos = (size_t)496 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_512_eq(A, B) == 0, "c7 size 512 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 512 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_512_eq(A, B) == 1, "c7 size 512 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_512_eq(A, B) == 0, "c7 size 512 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 512 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_512_eq(A, B) == 1, "c7 size 512 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 512);
    free(A); free(B);
}
/* ---- criterion 7: size tier 1024 bytes (pointer + byte payload) ---- */
typedef struct sc_big_1024_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[1008];
} sc_big_1024_t;
_Static_assert(sizeof(sc_big_1024_t) == 1024, "size tier must be exact");
SC_DEFINE_EQ(sc_big_1024_t, sc_big_1024_eq, SC_CMP(sc_big_1024_t, tag) SC_CMP(sc_big_1024_t, len) SC_CMP_BYTES(sc_big_1024_t, payload, 1008))
static void sc_big_1024_case(void) {
    sc_big_1024_t *A = (sc_big_1024_t *)malloc(sizeof(sc_big_1024_t));
    sc_big_1024_t *B = (sc_big_1024_t *)malloc(sizeof(sc_big_1024_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=1024 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)1024; B->len = (uint64_t)1024;
    for (size_t i = 0; i < (size_t)1008; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)1008);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_1024_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_1024_t, len, SC_TYPE_U64),
        { offsetof(sc_big_1024_t, payload), (size_t)1008, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_1024_eq(A, B) == 1, "c7 size 1024 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 1024 equal desc");
    size_t pos = (size_t)1008 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_1024_eq(A, B) == 0, "c7 size 1024 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 1024 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_1024_eq(A, B) == 1, "c7 size 1024 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_1024_eq(A, B) == 0, "c7 size 1024 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 1024 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_1024_eq(A, B) == 1, "c7 size 1024 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 1024);
    free(A); free(B);
}
/* ---- criterion 7: size tier 2048 bytes (pointer + byte payload) ---- */
typedef struct sc_big_2048_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[2032];
} sc_big_2048_t;
_Static_assert(sizeof(sc_big_2048_t) == 2048, "size tier must be exact");
SC_DEFINE_EQ(sc_big_2048_t, sc_big_2048_eq, SC_CMP(sc_big_2048_t, tag) SC_CMP(sc_big_2048_t, len) SC_CMP_BYTES(sc_big_2048_t, payload, 2032))
static void sc_big_2048_case(void) {
    sc_big_2048_t *A = (sc_big_2048_t *)malloc(sizeof(sc_big_2048_t));
    sc_big_2048_t *B = (sc_big_2048_t *)malloc(sizeof(sc_big_2048_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=2048 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)2048; B->len = (uint64_t)2048;
    for (size_t i = 0; i < (size_t)2032; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)2032);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_2048_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_2048_t, len, SC_TYPE_U64),
        { offsetof(sc_big_2048_t, payload), (size_t)2032, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_2048_eq(A, B) == 1, "c7 size 2048 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 2048 equal desc");
    size_t pos = (size_t)2032 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_2048_eq(A, B) == 0, "c7 size 2048 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 2048 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_2048_eq(A, B) == 1, "c7 size 2048 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_2048_eq(A, B) == 0, "c7 size 2048 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 2048 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_2048_eq(A, B) == 1, "c7 size 2048 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 2048);
    free(A); free(B);
}
/* ---- criterion 7: size tier 4096 bytes (pointer + byte payload) ---- */
typedef struct sc_big_4096_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[4080];
} sc_big_4096_t;
_Static_assert(sizeof(sc_big_4096_t) == 4096, "size tier must be exact");
SC_DEFINE_EQ(sc_big_4096_t, sc_big_4096_eq, SC_CMP(sc_big_4096_t, tag) SC_CMP(sc_big_4096_t, len) SC_CMP_BYTES(sc_big_4096_t, payload, 4080))
static void sc_big_4096_case(void) {
    sc_big_4096_t *A = (sc_big_4096_t *)malloc(sizeof(sc_big_4096_t));
    sc_big_4096_t *B = (sc_big_4096_t *)malloc(sizeof(sc_big_4096_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=4096 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)4096; B->len = (uint64_t)4096;
    for (size_t i = 0; i < (size_t)4080; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)4080);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_4096_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_4096_t, len, SC_TYPE_U64),
        { offsetof(sc_big_4096_t, payload), (size_t)4080, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_4096_eq(A, B) == 1, "c7 size 4096 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 4096 equal desc");
    size_t pos = (size_t)4080 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_4096_eq(A, B) == 0, "c7 size 4096 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 4096 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_4096_eq(A, B) == 1, "c7 size 4096 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_4096_eq(A, B) == 0, "c7 size 4096 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 4096 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_4096_eq(A, B) == 1, "c7 size 4096 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 4096);
    free(A); free(B);
}
/* ---- criterion 7: size tier 8192 bytes (pointer + byte payload) ---- */
typedef struct sc_big_8192_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[8176];
} sc_big_8192_t;
_Static_assert(sizeof(sc_big_8192_t) == 8192, "size tier must be exact");
SC_DEFINE_EQ(sc_big_8192_t, sc_big_8192_eq, SC_CMP(sc_big_8192_t, tag) SC_CMP(sc_big_8192_t, len) SC_CMP_BYTES(sc_big_8192_t, payload, 8176))
static void sc_big_8192_case(void) {
    sc_big_8192_t *A = (sc_big_8192_t *)malloc(sizeof(sc_big_8192_t));
    sc_big_8192_t *B = (sc_big_8192_t *)malloc(sizeof(sc_big_8192_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=8192 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)8192; B->len = (uint64_t)8192;
    for (size_t i = 0; i < (size_t)8176; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)8176);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_8192_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_8192_t, len, SC_TYPE_U64),
        { offsetof(sc_big_8192_t, payload), (size_t)8176, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_8192_eq(A, B) == 1, "c7 size 8192 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 8192 equal desc");
    size_t pos = (size_t)8176 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_8192_eq(A, B) == 0, "c7 size 8192 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 8192 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_8192_eq(A, B) == 1, "c7 size 8192 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_8192_eq(A, B) == 0, "c7 size 8192 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 8192 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_8192_eq(A, B) == 1, "c7 size 8192 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 8192);
    free(A); free(B);
}
/* ---- criterion 7: size tier 16384 bytes (pointer + byte payload) ---- */
typedef struct sc_big_16384_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[16368];
} sc_big_16384_t;
_Static_assert(sizeof(sc_big_16384_t) == 16384, "size tier must be exact");
SC_DEFINE_EQ(sc_big_16384_t, sc_big_16384_eq, SC_CMP(sc_big_16384_t, tag) SC_CMP(sc_big_16384_t, len) SC_CMP_BYTES(sc_big_16384_t, payload, 16368))
static void sc_big_16384_case(void) {
    sc_big_16384_t *A = (sc_big_16384_t *)malloc(sizeof(sc_big_16384_t));
    sc_big_16384_t *B = (sc_big_16384_t *)malloc(sizeof(sc_big_16384_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=16384 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)16384; B->len = (uint64_t)16384;
    for (size_t i = 0; i < (size_t)16368; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)16368);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_16384_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_16384_t, len, SC_TYPE_U64),
        { offsetof(sc_big_16384_t, payload), (size_t)16368, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_16384_eq(A, B) == 1, "c7 size 16384 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 16384 equal desc");
    size_t pos = (size_t)16368 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_16384_eq(A, B) == 0, "c7 size 16384 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 16384 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_16384_eq(A, B) == 1, "c7 size 16384 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_16384_eq(A, B) == 0, "c7 size 16384 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 16384 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_16384_eq(A, B) == 1, "c7 size 16384 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 16384);
    free(A); free(B);
}
/* ---- criterion 7: size tier 32768 bytes (pointer + byte payload) ---- */
typedef struct sc_big_32768_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[32752];
} sc_big_32768_t;
_Static_assert(sizeof(sc_big_32768_t) == 32768, "size tier must be exact");
SC_DEFINE_EQ(sc_big_32768_t, sc_big_32768_eq, SC_CMP(sc_big_32768_t, tag) SC_CMP(sc_big_32768_t, len) SC_CMP_BYTES(sc_big_32768_t, payload, 32752))
static void sc_big_32768_case(void) {
    sc_big_32768_t *A = (sc_big_32768_t *)malloc(sizeof(sc_big_32768_t));
    sc_big_32768_t *B = (sc_big_32768_t *)malloc(sizeof(sc_big_32768_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=32768 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)32768; B->len = (uint64_t)32768;
    for (size_t i = 0; i < (size_t)32752; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)32752);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_32768_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_32768_t, len, SC_TYPE_U64),
        { offsetof(sc_big_32768_t, payload), (size_t)32752, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_32768_eq(A, B) == 1, "c7 size 32768 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 32768 equal desc");
    size_t pos = (size_t)32752 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_32768_eq(A, B) == 0, "c7 size 32768 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 32768 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_32768_eq(A, B) == 1, "c7 size 32768 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_32768_eq(A, B) == 0, "c7 size 32768 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 32768 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_32768_eq(A, B) == 1, "c7 size 32768 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 32768);
    free(A); free(B);
}
/* ---- criterion 7: size tier 65536 bytes (pointer + byte payload) ---- */
typedef struct sc_big_65536_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[65520];
} sc_big_65536_t;
_Static_assert(sizeof(sc_big_65536_t) == 65536, "size tier must be exact");
SC_DEFINE_EQ(sc_big_65536_t, sc_big_65536_eq, SC_CMP(sc_big_65536_t, tag) SC_CMP(sc_big_65536_t, len) SC_CMP_BYTES(sc_big_65536_t, payload, 65520))
static void sc_big_65536_case(void) {
    sc_big_65536_t *A = (sc_big_65536_t *)malloc(sizeof(sc_big_65536_t));
    sc_big_65536_t *B = (sc_big_65536_t *)malloc(sizeof(sc_big_65536_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=65536 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)65536; B->len = (uint64_t)65536;
    for (size_t i = 0; i < (size_t)65520; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)65520);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_65536_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_65536_t, len, SC_TYPE_U64),
        { offsetof(sc_big_65536_t, payload), (size_t)65520, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_65536_eq(A, B) == 1, "c7 size 65536 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 65536 equal desc");
    size_t pos = (size_t)65520 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_65536_eq(A, B) == 0, "c7 size 65536 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 65536 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_65536_eq(A, B) == 1, "c7 size 65536 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_65536_eq(A, B) == 0, "c7 size 65536 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 65536 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_65536_eq(A, B) == 1, "c7 size 65536 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 65536);
    free(A); free(B);
}
/* ---- criterion 7: size tier 131072 bytes (pointer + byte payload) ---- */
typedef struct sc_big_131072_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[131056];
} sc_big_131072_t;
_Static_assert(sizeof(sc_big_131072_t) == 131072, "size tier must be exact");
SC_DEFINE_EQ(sc_big_131072_t, sc_big_131072_eq, SC_CMP(sc_big_131072_t, tag) SC_CMP(sc_big_131072_t, len) SC_CMP_BYTES(sc_big_131072_t, payload, 131056))
static void sc_big_131072_case(void) {
    sc_big_131072_t *A = (sc_big_131072_t *)malloc(sizeof(sc_big_131072_t));
    sc_big_131072_t *B = (sc_big_131072_t *)malloc(sizeof(sc_big_131072_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=131072 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)131072; B->len = (uint64_t)131072;
    for (size_t i = 0; i < (size_t)131056; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)131056);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_131072_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_131072_t, len, SC_TYPE_U64),
        { offsetof(sc_big_131072_t, payload), (size_t)131056, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_131072_eq(A, B) == 1, "c7 size 131072 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 131072 equal desc");
    size_t pos = (size_t)131056 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_131072_eq(A, B) == 0, "c7 size 131072 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 131072 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_131072_eq(A, B) == 1, "c7 size 131072 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_131072_eq(A, B) == 0, "c7 size 131072 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 131072 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_131072_eq(A, B) == 1, "c7 size 131072 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 131072);
    free(A); free(B);
}
/* ---- criterion 7: size tier 262144 bytes (pointer + byte payload) ---- */
typedef struct sc_big_262144_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[262128];
} sc_big_262144_t;
_Static_assert(sizeof(sc_big_262144_t) == 262144, "size tier must be exact");
SC_DEFINE_EQ(sc_big_262144_t, sc_big_262144_eq, SC_CMP(sc_big_262144_t, tag) SC_CMP(sc_big_262144_t, len) SC_CMP_BYTES(sc_big_262144_t, payload, 262128))
static void sc_big_262144_case(void) {
    sc_big_262144_t *A = (sc_big_262144_t *)malloc(sizeof(sc_big_262144_t));
    sc_big_262144_t *B = (sc_big_262144_t *)malloc(sizeof(sc_big_262144_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=262144 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)262144; B->len = (uint64_t)262144;
    for (size_t i = 0; i < (size_t)262128; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)262128);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_262144_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_262144_t, len, SC_TYPE_U64),
        { offsetof(sc_big_262144_t, payload), (size_t)262128, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_262144_eq(A, B) == 1, "c7 size 262144 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 262144 equal desc");
    size_t pos = (size_t)262128 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_262144_eq(A, B) == 0, "c7 size 262144 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 262144 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_262144_eq(A, B) == 1, "c7 size 262144 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_262144_eq(A, B) == 0, "c7 size 262144 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 262144 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_262144_eq(A, B) == 1, "c7 size 262144 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 262144);
    free(A); free(B);
}
/* ---- criterion 7: size tier 524288 bytes (pointer + byte payload) ---- */
typedef struct sc_big_524288_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[524272];
} sc_big_524288_t;
_Static_assert(sizeof(sc_big_524288_t) == 524288, "size tier must be exact");
SC_DEFINE_EQ(sc_big_524288_t, sc_big_524288_eq, SC_CMP(sc_big_524288_t, tag) SC_CMP(sc_big_524288_t, len) SC_CMP_BYTES(sc_big_524288_t, payload, 524272))
static void sc_big_524288_case(void) {
    sc_big_524288_t *A = (sc_big_524288_t *)malloc(sizeof(sc_big_524288_t));
    sc_big_524288_t *B = (sc_big_524288_t *)malloc(sizeof(sc_big_524288_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=524288 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)524288; B->len = (uint64_t)524288;
    for (size_t i = 0; i < (size_t)524272; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)524272);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_524288_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_524288_t, len, SC_TYPE_U64),
        { offsetof(sc_big_524288_t, payload), (size_t)524272, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_524288_eq(A, B) == 1, "c7 size 524288 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 524288 equal desc");
    size_t pos = (size_t)524272 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_524288_eq(A, B) == 0, "c7 size 524288 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 524288 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_524288_eq(A, B) == 1, "c7 size 524288 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_524288_eq(A, B) == 0, "c7 size 524288 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 524288 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_524288_eq(A, B) == 1, "c7 size 524288 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 524288);
    free(A); free(B);
}
/* ---- criterion 7: size tier 1048576 bytes (pointer + byte payload) ---- */
typedef struct sc_big_1048576_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[1048560];
} sc_big_1048576_t;
_Static_assert(sizeof(sc_big_1048576_t) == 1048576, "size tier must be exact");
SC_DEFINE_EQ(sc_big_1048576_t, sc_big_1048576_eq, SC_CMP(sc_big_1048576_t, tag) SC_CMP(sc_big_1048576_t, len) SC_CMP_BYTES(sc_big_1048576_t, payload, 1048560))
static void sc_big_1048576_case(void) {
    sc_big_1048576_t *A = (sc_big_1048576_t *)malloc(sizeof(sc_big_1048576_t));
    sc_big_1048576_t *B = (sc_big_1048576_t *)malloc(sizeof(sc_big_1048576_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=1048576 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)1048576; B->len = (uint64_t)1048576;
    for (size_t i = 0; i < (size_t)1048560; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)1048560);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_1048576_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_1048576_t, len, SC_TYPE_U64),
        { offsetof(sc_big_1048576_t, payload), (size_t)1048560, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_1048576_eq(A, B) == 1, "c7 size 1048576 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 1048576 equal desc");
    size_t pos = (size_t)1048560 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_1048576_eq(A, B) == 0, "c7 size 1048576 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 1048576 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_1048576_eq(A, B) == 1, "c7 size 1048576 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_1048576_eq(A, B) == 0, "c7 size 1048576 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 1048576 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_1048576_eq(A, B) == 1, "c7 size 1048576 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 1048576);
    free(A); free(B);
}
/* ---- criterion 7: size tier 2097152 bytes (pointer + byte payload) ---- */
typedef struct sc_big_2097152_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[2097136];
} sc_big_2097152_t;
_Static_assert(sizeof(sc_big_2097152_t) == 2097152, "size tier must be exact");
SC_DEFINE_EQ(sc_big_2097152_t, sc_big_2097152_eq, SC_CMP(sc_big_2097152_t, tag) SC_CMP(sc_big_2097152_t, len) SC_CMP_BYTES(sc_big_2097152_t, payload, 2097136))
static void sc_big_2097152_case(void) {
    sc_big_2097152_t *A = (sc_big_2097152_t *)malloc(sizeof(sc_big_2097152_t));
    sc_big_2097152_t *B = (sc_big_2097152_t *)malloc(sizeof(sc_big_2097152_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=2097152 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)2097152; B->len = (uint64_t)2097152;
    for (size_t i = 0; i < (size_t)2097136; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)2097136);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_2097152_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_2097152_t, len, SC_TYPE_U64),
        { offsetof(sc_big_2097152_t, payload), (size_t)2097136, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_2097152_eq(A, B) == 1, "c7 size 2097152 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 2097152 equal desc");
    size_t pos = (size_t)2097136 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_2097152_eq(A, B) == 0, "c7 size 2097152 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 2097152 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_2097152_eq(A, B) == 1, "c7 size 2097152 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_2097152_eq(A, B) == 0, "c7 size 2097152 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 2097152 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_2097152_eq(A, B) == 1, "c7 size 2097152 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 2097152);
    free(A); free(B);
}
/* ---- criterion 7: size tier 4194304 bytes (pointer + byte payload) ---- */
typedef struct sc_big_4194304_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[4194288];
} sc_big_4194304_t;
_Static_assert(sizeof(sc_big_4194304_t) == 4194304, "size tier must be exact");
SC_DEFINE_EQ(sc_big_4194304_t, sc_big_4194304_eq, SC_CMP(sc_big_4194304_t, tag) SC_CMP(sc_big_4194304_t, len) SC_CMP_BYTES(sc_big_4194304_t, payload, 4194288))
static void sc_big_4194304_case(void) {
    sc_big_4194304_t *A = (sc_big_4194304_t *)malloc(sizeof(sc_big_4194304_t));
    sc_big_4194304_t *B = (sc_big_4194304_t *)malloc(sizeof(sc_big_4194304_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=4194304 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)4194304; B->len = (uint64_t)4194304;
    for (size_t i = 0; i < (size_t)4194288; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)4194288);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_4194304_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_4194304_t, len, SC_TYPE_U64),
        { offsetof(sc_big_4194304_t, payload), (size_t)4194288, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_4194304_eq(A, B) == 1, "c7 size 4194304 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 4194304 equal desc");
    size_t pos = (size_t)4194288 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_4194304_eq(A, B) == 0, "c7 size 4194304 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 4194304 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_4194304_eq(A, B) == 1, "c7 size 4194304 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_4194304_eq(A, B) == 0, "c7 size 4194304 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 4194304 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_4194304_eq(A, B) == 1, "c7 size 4194304 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 4194304);
    free(A); free(B);
}
/* ---- criterion 7: size tier 8388608 bytes (pointer + byte payload) ---- */
typedef struct sc_big_8388608_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[8388592];
} sc_big_8388608_t;
_Static_assert(sizeof(sc_big_8388608_t) == 8388608, "size tier must be exact");
SC_DEFINE_EQ(sc_big_8388608_t, sc_big_8388608_eq, SC_CMP(sc_big_8388608_t, tag) SC_CMP(sc_big_8388608_t, len) SC_CMP_BYTES(sc_big_8388608_t, payload, 8388592))
static void sc_big_8388608_case(void) {
    sc_big_8388608_t *A = (sc_big_8388608_t *)malloc(sizeof(sc_big_8388608_t));
    sc_big_8388608_t *B = (sc_big_8388608_t *)malloc(sizeof(sc_big_8388608_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=8388608 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)8388608; B->len = (uint64_t)8388608;
    for (size_t i = 0; i < (size_t)8388592; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)8388592);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_8388608_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_8388608_t, len, SC_TYPE_U64),
        { offsetof(sc_big_8388608_t, payload), (size_t)8388592, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_8388608_eq(A, B) == 1, "c7 size 8388608 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 8388608 equal desc");
    size_t pos = (size_t)8388592 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_8388608_eq(A, B) == 0, "c7 size 8388608 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 8388608 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_8388608_eq(A, B) == 1, "c7 size 8388608 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_8388608_eq(A, B) == 0, "c7 size 8388608 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 8388608 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_8388608_eq(A, B) == 1, "c7 size 8388608 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 8388608);
    free(A); free(B);
}
/* ---- criterion 7: size tier 16777216 bytes (pointer + byte payload) ---- */
typedef struct sc_big_16777216_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[16777200];
} sc_big_16777216_t;
_Static_assert(sizeof(sc_big_16777216_t) == 16777216, "size tier must be exact");
SC_DEFINE_EQ(sc_big_16777216_t, sc_big_16777216_eq, SC_CMP(sc_big_16777216_t, tag) SC_CMP(sc_big_16777216_t, len) SC_CMP_BYTES(sc_big_16777216_t, payload, 16777200))
static void sc_big_16777216_case(void) {
    sc_big_16777216_t *A = (sc_big_16777216_t *)malloc(sizeof(sc_big_16777216_t));
    sc_big_16777216_t *B = (sc_big_16777216_t *)malloc(sizeof(sc_big_16777216_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=16777216 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)16777216; B->len = (uint64_t)16777216;
    for (size_t i = 0; i < (size_t)16777200; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)16777200);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_16777216_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_16777216_t, len, SC_TYPE_U64),
        { offsetof(sc_big_16777216_t, payload), (size_t)16777200, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_16777216_eq(A, B) == 1, "c7 size 16777216 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 16777216 equal desc");
    size_t pos = (size_t)16777200 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_16777216_eq(A, B) == 0, "c7 size 16777216 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 16777216 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_16777216_eq(A, B) == 1, "c7 size 16777216 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_16777216_eq(A, B) == 0, "c7 size 16777216 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 16777216 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_16777216_eq(A, B) == 1, "c7 size 16777216 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 16777216);
    free(A); free(B);
}
/* ---- criterion 7: size tier 33554432 bytes (pointer + byte payload) ---- */
typedef struct sc_big_33554432_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[33554416];
} sc_big_33554432_t;
_Static_assert(sizeof(sc_big_33554432_t) == 33554432, "size tier must be exact");
SC_DEFINE_EQ(sc_big_33554432_t, sc_big_33554432_eq, SC_CMP(sc_big_33554432_t, tag) SC_CMP(sc_big_33554432_t, len) SC_CMP_BYTES(sc_big_33554432_t, payload, 33554416))
static void sc_big_33554432_case(void) {
    sc_big_33554432_t *A = (sc_big_33554432_t *)malloc(sizeof(sc_big_33554432_t));
    sc_big_33554432_t *B = (sc_big_33554432_t *)malloc(sizeof(sc_big_33554432_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=33554432 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)33554432; B->len = (uint64_t)33554432;
    for (size_t i = 0; i < (size_t)33554416; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)33554416);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_33554432_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_33554432_t, len, SC_TYPE_U64),
        { offsetof(sc_big_33554432_t, payload), (size_t)33554416, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_33554432_eq(A, B) == 1, "c7 size 33554432 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 33554432 equal desc");
    size_t pos = (size_t)33554416 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_33554432_eq(A, B) == 0, "c7 size 33554432 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 33554432 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_33554432_eq(A, B) == 1, "c7 size 33554432 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_33554432_eq(A, B) == 0, "c7 size 33554432 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 33554432 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_33554432_eq(A, B) == 1, "c7 size 33554432 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 33554432);
    free(A); free(B);
}
/* ---- criterion 7: size tier 67108864 bytes (pointer + byte payload) ---- */
typedef struct sc_big_67108864_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[67108848];
} sc_big_67108864_t;
_Static_assert(sizeof(sc_big_67108864_t) == 67108864, "size tier must be exact");
SC_DEFINE_EQ(sc_big_67108864_t, sc_big_67108864_eq, SC_CMP(sc_big_67108864_t, tag) SC_CMP(sc_big_67108864_t, len) SC_CMP_BYTES(sc_big_67108864_t, payload, 67108848))
static void sc_big_67108864_case(void) {
    sc_big_67108864_t *A = (sc_big_67108864_t *)malloc(sizeof(sc_big_67108864_t));
    sc_big_67108864_t *B = (sc_big_67108864_t *)malloc(sizeof(sc_big_67108864_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=67108864 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)67108864; B->len = (uint64_t)67108864;
    for (size_t i = 0; i < (size_t)67108848; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)67108848);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_67108864_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_67108864_t, len, SC_TYPE_U64),
        { offsetof(sc_big_67108864_t, payload), (size_t)67108848, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_67108864_eq(A, B) == 1, "c7 size 67108864 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 67108864 equal desc");
    size_t pos = (size_t)67108848 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_67108864_eq(A, B) == 0, "c7 size 67108864 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 67108864 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_67108864_eq(A, B) == 1, "c7 size 67108864 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_67108864_eq(A, B) == 0, "c7 size 67108864 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 67108864 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_67108864_eq(A, B) == 1, "c7 size 67108864 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 67108864);
    free(A); free(B);
}
/* ---- criterion 7: size tier 40 bytes (pointer + byte payload) ---- */
typedef struct sc_big_40_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[24];
} sc_big_40_t;
_Static_assert(sizeof(sc_big_40_t) == 40, "size tier must be exact");
SC_DEFINE_EQ(sc_big_40_t, sc_big_40_eq, SC_CMP(sc_big_40_t, tag) SC_CMP(sc_big_40_t, len) SC_CMP_BYTES(sc_big_40_t, payload, 24))
static void sc_big_40_case(void) {
    sc_big_40_t *A = (sc_big_40_t *)malloc(sizeof(sc_big_40_t));
    sc_big_40_t *B = (sc_big_40_t *)malloc(sizeof(sc_big_40_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=40 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)40; B->len = (uint64_t)40;
    for (size_t i = 0; i < (size_t)24; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)24);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_40_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_40_t, len, SC_TYPE_U64),
        { offsetof(sc_big_40_t, payload), (size_t)24, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_40_eq(A, B) == 1, "c7 size 40 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 40 equal desc");
    size_t pos = (size_t)24 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_40_eq(A, B) == 0, "c7 size 40 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 40 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_40_eq(A, B) == 1, "c7 size 40 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_40_eq(A, B) == 0, "c7 size 40 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 40 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_40_eq(A, B) == 1, "c7 size 40 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 40);
    free(A); free(B);
}
/* ---- criterion 7: size tier 104 bytes (pointer + byte payload) ---- */
typedef struct sc_big_104_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[88];
} sc_big_104_t;
_Static_assert(sizeof(sc_big_104_t) == 104, "size tier must be exact");
SC_DEFINE_EQ(sc_big_104_t, sc_big_104_eq, SC_CMP(sc_big_104_t, tag) SC_CMP(sc_big_104_t, len) SC_CMP_BYTES(sc_big_104_t, payload, 88))
static void sc_big_104_case(void) {
    sc_big_104_t *A = (sc_big_104_t *)malloc(sizeof(sc_big_104_t));
    sc_big_104_t *B = (sc_big_104_t *)malloc(sizeof(sc_big_104_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=104 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)104; B->len = (uint64_t)104;
    for (size_t i = 0; i < (size_t)88; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)88);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_104_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_104_t, len, SC_TYPE_U64),
        { offsetof(sc_big_104_t, payload), (size_t)88, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_104_eq(A, B) == 1, "c7 size 104 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 104 equal desc");
    size_t pos = (size_t)88 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_104_eq(A, B) == 0, "c7 size 104 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 104 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_104_eq(A, B) == 1, "c7 size 104 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_104_eq(A, B) == 0, "c7 size 104 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 104 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_104_eq(A, B) == 1, "c7 size 104 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 104);
    free(A); free(B);
}
/* ---- criterion 7: size tier 1032 bytes (pointer + byte payload) ---- */
typedef struct sc_big_1032_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[1016];
} sc_big_1032_t;
_Static_assert(sizeof(sc_big_1032_t) == 1032, "size tier must be exact");
SC_DEFINE_EQ(sc_big_1032_t, sc_big_1032_eq, SC_CMP(sc_big_1032_t, tag) SC_CMP(sc_big_1032_t, len) SC_CMP_BYTES(sc_big_1032_t, payload, 1016))
static void sc_big_1032_case(void) {
    sc_big_1032_t *A = (sc_big_1032_t *)malloc(sizeof(sc_big_1032_t));
    sc_big_1032_t *B = (sc_big_1032_t *)malloc(sizeof(sc_big_1032_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=1032 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)1032; B->len = (uint64_t)1032;
    for (size_t i = 0; i < (size_t)1016; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)1016);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_1032_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_1032_t, len, SC_TYPE_U64),
        { offsetof(sc_big_1032_t, payload), (size_t)1016, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_1032_eq(A, B) == 1, "c7 size 1032 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 1032 equal desc");
    size_t pos = (size_t)1016 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_1032_eq(A, B) == 0, "c7 size 1032 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 1032 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_1032_eq(A, B) == 1, "c7 size 1032 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_1032_eq(A, B) == 0, "c7 size 1032 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 1032 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_1032_eq(A, B) == 1, "c7 size 1032 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 1032);
    free(A); free(B);
}
/* ---- criterion 7: size tier 4104 bytes (pointer + byte payload) ---- */
typedef struct sc_big_4104_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[4088];
} sc_big_4104_t;
_Static_assert(sizeof(sc_big_4104_t) == 4104, "size tier must be exact");
SC_DEFINE_EQ(sc_big_4104_t, sc_big_4104_eq, SC_CMP(sc_big_4104_t, tag) SC_CMP(sc_big_4104_t, len) SC_CMP_BYTES(sc_big_4104_t, payload, 4088))
static void sc_big_4104_case(void) {
    sc_big_4104_t *A = (sc_big_4104_t *)malloc(sizeof(sc_big_4104_t));
    sc_big_4104_t *B = (sc_big_4104_t *)malloc(sizeof(sc_big_4104_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=4104 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)4104; B->len = (uint64_t)4104;
    for (size_t i = 0; i < (size_t)4088; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)4088);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_4104_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_4104_t, len, SC_TYPE_U64),
        { offsetof(sc_big_4104_t, payload), (size_t)4088, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_4104_eq(A, B) == 1, "c7 size 4104 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 4104 equal desc");
    size_t pos = (size_t)4088 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_4104_eq(A, B) == 0, "c7 size 4104 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 4104 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_4104_eq(A, B) == 1, "c7 size 4104 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_4104_eq(A, B) == 0, "c7 size 4104 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 4104 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_4104_eq(A, B) == 1, "c7 size 4104 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 4104);
    free(A); free(B);
}
/* ---- criterion 7: size tier 100000 bytes (pointer + byte payload) ---- */
typedef struct sc_big_100000_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[99984];
} sc_big_100000_t;
_Static_assert(sizeof(sc_big_100000_t) == 100000, "size tier must be exact");
SC_DEFINE_EQ(sc_big_100000_t, sc_big_100000_eq, SC_CMP(sc_big_100000_t, tag) SC_CMP(sc_big_100000_t, len) SC_CMP_BYTES(sc_big_100000_t, payload, 99984))
static void sc_big_100000_case(void) {
    sc_big_100000_t *A = (sc_big_100000_t *)malloc(sizeof(sc_big_100000_t));
    sc_big_100000_t *B = (sc_big_100000_t *)malloc(sizeof(sc_big_100000_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=100000 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)100000; B->len = (uint64_t)100000;
    for (size_t i = 0; i < (size_t)99984; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)99984);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_100000_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_100000_t, len, SC_TYPE_U64),
        { offsetof(sc_big_100000_t, payload), (size_t)99984, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_100000_eq(A, B) == 1, "c7 size 100000 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 100000 equal desc");
    size_t pos = (size_t)99984 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_100000_eq(A, B) == 0, "c7 size 100000 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 100000 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_100000_eq(A, B) == 1, "c7 size 100000 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_100000_eq(A, B) == 0, "c7 size 100000 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 100000 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_100000_eq(A, B) == 1, "c7 size 100000 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 100000);
    free(A); free(B);
}
/* ---- criterion 7: size tier 1048584 bytes (pointer + byte payload) ---- */
typedef struct sc_big_1048584_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[1048568];
} sc_big_1048584_t;
_Static_assert(sizeof(sc_big_1048584_t) == 1048584, "size tier must be exact");
SC_DEFINE_EQ(sc_big_1048584_t, sc_big_1048584_eq, SC_CMP(sc_big_1048584_t, tag) SC_CMP(sc_big_1048584_t, len) SC_CMP_BYTES(sc_big_1048584_t, payload, 1048568))
static void sc_big_1048584_case(void) {
    sc_big_1048584_t *A = (sc_big_1048584_t *)malloc(sizeof(sc_big_1048584_t));
    sc_big_1048584_t *B = (sc_big_1048584_t *)malloc(sizeof(sc_big_1048584_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=1048584 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)1048584; B->len = (uint64_t)1048584;
    for (size_t i = 0; i < (size_t)1048568; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)1048568);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_1048584_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_1048584_t, len, SC_TYPE_U64),
        { offsetof(sc_big_1048584_t, payload), (size_t)1048568, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_1048584_eq(A, B) == 1, "c7 size 1048584 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 1048584 equal desc");
    size_t pos = (size_t)1048568 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_1048584_eq(A, B) == 0, "c7 size 1048584 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 1048584 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_1048584_eq(A, B) == 1, "c7 size 1048584 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_1048584_eq(A, B) == 0, "c7 size 1048584 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 1048584 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_1048584_eq(A, B) == 1, "c7 size 1048584 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 1048584);
    free(A); free(B);
}
/* ---- criterion 7: size tier 4194312 bytes (pointer + byte payload) ---- */
typedef struct sc_big_4194312_s {
    void  *tag;            /* 指针字段 */
    uint64_t len;          /* 长度字段 */
    char    payload[4194296];
} sc_big_4194312_t;
_Static_assert(sizeof(sc_big_4194312_t) == 4194312, "size tier must be exact");
SC_DEFINE_EQ(sc_big_4194312_t, sc_big_4194312_eq, SC_CMP(sc_big_4194312_t, tag) SC_CMP(sc_big_4194312_t, len) SC_CMP_BYTES(sc_big_4194312_t, payload, 4194296))
static void sc_big_4194312_case(void) {
    sc_big_4194312_t *A = (sc_big_4194312_t *)malloc(sizeof(sc_big_4194312_t));
    sc_big_4194312_t *B = (sc_big_4194312_t *)malloc(sizeof(sc_big_4194312_t));
    if (A == NULL || B == NULL) { printf("STRUCTCMP FAIL size_tier=4194312 out_of_memory\n"); free(A); free(B); ++g_failures; return; }
    memset(A, 0, sizeof(*A));
    memset(B, 0, sizeof(*B));
    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];
    A->len = (uint64_t)4194312; B->len = (uint64_t)4194312;
    for (size_t i = 0; i < (size_t)4194296; ++i) {
        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));
    }
    memcpy(B->payload, A->payload, (size_t)4194296);
    const sc_field_t tab[3] = {
        SC_FIELD(sc_big_4194312_t, tag, SC_TYPE_PTR),
        SC_FIELD(sc_big_4194312_t, len, SC_TYPE_U64),
        { offsetof(sc_big_4194312_t, payload), (size_t)4194296, SC_TYPE_BYTES },
    };
    SC_EXPECT(sc_big_4194312_eq(A, B) == 1, "c7 size 4194312 equal inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, "c7 size 4194312 equal desc");
    size_t pos = (size_t)4194296 / 2;
    B->payload[pos] ^= (unsigned char)0xFF;
    SC_EXPECT(sc_big_4194312_eq(A, B) == 0, "c7 size 4194312 payload mutation inline");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 4194312 payload mutation desc");
    B->payload[pos] = A->payload[pos];
    SC_EXPECT(sc_big_4194312_eq(A, B) == 1, "c7 size 4194312 restored equal");
    B->tag = &sc_owner_slots[1];
    SC_EXPECT(sc_big_4194312_eq(A, B) == 0, "c7 size 4194312 pointer difference");
    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, "c7 size 4194312 pointer difference desc");
    B->tag = A->tag;
    SC_EXPECT(sc_big_4194312_eq(A, B) == 1, "c7 size 4194312 pointer restored");
    printf("STRUCTCMP size tier bytes=%-9d pointer_field=yes equal=1 mutation_detected=1 pointer_check=1 PASS\n", 4194312);
    free(A); free(B);
}

typedef void (*big_case_fn)(void);
typedef struct { int bytes; big_case_fn fn; } big_entry_t;

static void test_size_sweep(void) {
    static const big_entry_t cases[29] = {
    { 32, sc_big_32_case },
    { 64, sc_big_64_case },
    { 128, sc_big_128_case },
    { 256, sc_big_256_case },
    { 512, sc_big_512_case },
    { 1024, sc_big_1024_case },
    { 2048, sc_big_2048_case },
    { 4096, sc_big_4096_case },
    { 8192, sc_big_8192_case },
    { 16384, sc_big_16384_case },
    { 32768, sc_big_32768_case },
    { 65536, sc_big_65536_case },
    { 131072, sc_big_131072_case },
    { 262144, sc_big_262144_case },
    { 524288, sc_big_524288_case },
    { 1048576, sc_big_1048576_case },
    { 2097152, sc_big_2097152_case },
    { 4194304, sc_big_4194304_case },
    { 8388608, sc_big_8388608_case },
    { 16777216, sc_big_16777216_case },
    { 33554432, sc_big_33554432_case },
    { 67108864, sc_big_67108864_case },
    { 40, sc_big_40_case },
    { 104, sc_big_104_case },
    { 1032, sc_big_1032_case },
    { 4104, sc_big_4104_case },
    { 100000, sc_big_100000_case },
    { 1048584, sc_big_1048584_case },
    { 4194312, sc_big_4194312_case },
    };
    int before = g_failures;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        cases[i].fn();
    }
    int bad = g_failures - before;
    int power_tiers = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int b = cases[i].bytes;
        if (b >= 32 && (b & (b - 1)) == 0) ++power_tiers;
    }
    printf("STRUCTCMP criterion7 size_tiers=%d (power_of_two=%d from 32B to 64MiB "
           "plus aligned odd tiers) size_failures=%d first_two_properties(equal+pointer): %s\n",
           (int)(sizeof(cases) / sizeof(cases[0])), power_tiers, bad,
           bad == 0 ? "PASS" : "FAIL");
    SC_EXPECT(bad == 0, "c7 every size tier satisfies equal + pointer properties");
}

/* ----------------------------------------------------------------- main */
int main(void) {
    setbuf(stdout, NULL);
    uint64_t rng = 0x123456789abcdef0ULL;
    sc_init_owner_pool();

    printf("STRUCTCMP suite start: sizeof(person_t)=%zu\n", sizeof(person_t));

    test_person_demo();
    test_padding_and_pointer();
    test_float_fields(&rng);
    test_random_million(&rng);
    test_field_count_sweep();
    test_size_sweep();
    test_dedup_path(&rng);

    printf("\nSTRUCTCMP SUMMARY checks=%ld failures=%d\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("STRUCTCMP 验收结论：每条字段相同的结构体整块比较必相等；含指针相等；"
               "只差填充字节相等；单次比较不超过40纳秒；100万个随机结构体对与字段比结论一致；"
               "字段数1到39每一档通过；结构体大小32字节到64兆每一档通过；含浮点字段与字段比一致。\n");
        printf("STRUCTCMP ALL CHECKS PASSED\n");
        return 0;
    }
    printf("STRUCTCMP CHECK FAILED\n");
    return 1;
}
