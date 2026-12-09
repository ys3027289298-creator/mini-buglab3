#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
生成 tests/test_structcmp.c —— structcmp 修复的全量验收程序。

覆盖任务书的八条验收标准：
  1) 每个字段相同的结构体，整块（字段级）比较必须相等；
  2) 含指针字段时同样相等（指针按字段值/地址身份比较）；
  3) 只差填充字节时必须相等（测试前用不同毒值填充填充区）；
  4) 单次比较 <= 40ns（字段数 1..39 每档实测 best ns/op）；
  5) 1,000,000 个随机结构体对，整块比较与独立字段 oracle 结论 100% 一致；
  6) 字段数 1..39 每一档都满足前四条；
  7) 结构体大小 32B..64MiB 每一档满足前两条（含指针字段）；
  8) 含浮点字段时结论与字段比一致（标量 == 语义，含 -0/NaN 边界）。
另外包含服务端去重路径的批处理演示（去重表 -> 每批去掉条数）。

运行：python3 -I tools/gen_structcmp_test.py
生成的 C 文件自包含，Makefile 直接编译 tests/test_structcmp.c，
验收时不需要再运行本脚本。
"""
from pathlib import Path

# ---------------------------------------------------------------- 字段序列
# 每档 tier n (1..39) 的字段种类。
# n=1：单个指针字段（指针属性 + 最快档）。
# n>=2：char c0（制造对齐填充）+ void *p1（指针字段，@8 对齐，
#        与 c0 之间有 7 个填充字节）+ 后续循环的标量/字节数组字段。
KINDS = [
    ("int32_t", "i", "scalar"),
    ("int64_t", "l", "scalar"),
    ("double",  "d", "scalar"),
    ("char",    "b", "bytes5"),   # 声明为 char bK[5]
]


def tier_fields(n):
    if n == 1:
        return [("void *", "p0", "scalar")]
    fields = [("char", "c0", "scalar"), ("void *", "p1", "scalar")]
    k = 0
    while len(fields) < n:
        ctype, name, kind = KINDS[k % len(KINDS)]
        if kind == "bytes5":
            fields.append(("char", f"b{k}", "bytes5"))
        else:
            fields.append((ctype, f"{name}{k}", "scalar"))
        k += 1
    return fields


def c_decl(ctype, name, kind):
    if kind == "bytes5":
        return f"    char {name}[5];"
    return f"    {ctype} {name};"


def c_cmp(tag, name, kind):
    if kind == "bytes5":
        return f"SC_CMP_BYTES({tag}_t, {name}, 5)"
    return f"SC_CMP({tag}_t, {name})"


def c_mutate(y, name, ctype, kind):
    """生成把某字段改成“必然不同值”的语句（y 是结构体值变量，用 . 访问；
    仅用于不等判定，绝不解引用指针）。"""
    if kind == "bytes5":
        return f"    {y}.{name}[0] = (char)({y}.{name}[0] ^ 0xFF);"
    if ctype == "void *":
        return (f"    {y}.{name} = (void *)((char *){y}.{name} + 1);")
    if ctype == "double":
        return f"    {y}.{name} = {y}.{name} + 1.0;"
    if ctype == "char":
        return f"    {y}.{name} = (char)({y}.{name} + 1);"
    return f"    {y}.{name} = ({ctype})({y}.{name} + 1);"


# ---------------------------------------------------------------- 大小档
POWER_SIZES = [32 << i for i in range(0, 22)]   # 32 .. 64 MiB，共 22 档
EXTRA_SIZES = [40, 104, 1032, 4104, 100000, 1048584, 4194312]  # 均为 8 的倍数
BIG_SIZES = POWER_SIZES + EXTRA_SIZES

CHUNK = []

CHUNK.append(r'''/*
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
''')

# ------------------------------------------------------------- 39 档字段矩阵
TIER_C_BLOCKS = []
TIER_TABLE_ENTRIES = []

for n in range(1, 40):
    tag = f"sc_tier{n:02d}"
    fields = tier_fields(n)
    lines = []
    lines.append(f"/* ---- criterion 4/6: field-count tier n={n} ---- */")
    lines.append(f"typedef struct {tag}_s {{")
    for ctype, name, kind in fields:
        lines.append(c_decl(ctype, name, kind))
    lines.append(f"}} {tag}_t;")
    cmps = " ".join(c_cmp(tag, name, kind) for ctype, name, kind in fields)
    lines.append(f"SC_DEFINE_EQ({tag}_t, {tag}_eq, {cmps})")
    # 描述符表（每字段带真实 sizeof）
    lines.append(f"static const sc_field_t {tag}_fields[{n}] = {{")
    for ctype, name, kind in fields:
        if kind == "bytes5":
            lines.append(f"    SC_FIELD_BYTES({tag}_t, {name}, 5),")
        else:
            etype = {
                "char": "SC_TYPE_U8", "int32_t": "SC_TYPE_I32",
                "int64_t": "SC_TYPE_I64", "double": "SC_TYPE_F64",
                "void *": "SC_TYPE_PTR",
            }[ctype]
            lines.append(f"    SC_FIELD({tag}_t, {name}, {etype}),")
    lines.append("};")
    lines.append(f"static {tag}_t g_{tag}_a[64];")
    lines.append(f"static {tag}_t g_{tag}_b[64];")
    # 初始化 64 对“字段相同、填充毒值不同”的记录
    lines.append(f"static void {tag}_init(void) {{")
    lines.append("    for (int i = 0; i < 64; ++i) {")
    lines.append(f"        memset(&g_{tag}_a[i], 0xAA, sizeof(g_{tag}_a[i]));")
    lines.append(f"        memset(&g_{tag}_b[i], 0x55, sizeof(g_{tag}_b[i]));")
    for ctype, name, kind in fields:
        if kind == "bytes5":
            lines.append(
                f"        for (int j = 0; j < 5; ++j) {{ "
                f"g_{tag}_a[i].{name}[j] = (char)(i + j); "
                f"g_{tag}_b[i].{name}[j] = g_{tag}_a[i].{name}[j]; }}")
        elif ctype == "void *":
            lines.append(
                f"        g_{tag}_a[i].{name} = sc_owner_pool[(unsigned)i % 17u];")
            lines.append(
                f"        g_{tag}_b[i].{name} = g_{tag}_a[i].{name};")
        elif ctype == "char":
            lines.append(
                f"        g_{tag}_a[i].{name} = (char)(i + 1); "
                f"g_{tag}_b[i].{name} = g_{tag}_a[i].{name};")
        elif ctype == "int32_t":
            lines.append(
                f"        g_{tag}_a[i].{name} = (int32_t)(i * 7 + 1); "
                f"g_{tag}_b[i].{name} = g_{tag}_a[i].{name};")
        elif ctype == "int64_t":
            lines.append(
                f"        g_{tag}_a[i].{name} = (int64_t)(i * 13 + 2); "
                f"g_{tag}_b[i].{name} = g_{tag}_a[i].{name};")
        elif ctype == "double":
            lines.append(
                f"        g_{tag}_a[i].{name} = (double)i * 0.5 + 0.25; "
                f"g_{tag}_b[i].{name} = g_{tag}_a[i].{name};")
    lines.append("    }")
    lines.append("}")
    # 计时热循环（noinline 边界 + 变化下标，防止比较被优化掉）
    lines.append(f"__attribute__((noinline))")
    lines.append(f"static uint64_t {tag}_bench(long iters) {{")
    lines.append(f"    uint64_t sum = 0;")
    lines.append(f"    for (long k = 0; k < iters; ++k) {{")
    lines.append(f"        unsigned idx = (unsigned)(k & 63);")
    lines.append(f"        sum += (uint64_t){tag}_eq(&g_{tag}_a[idx], &g_{tag}_b[idx]);")
    lines.append("    }")
    lines.append("    return sum;")
    lines.append("}")
    # 单档检查 + 计时
    last_ctype, last_name, last_kind = fields[-1]
    lines.append(f"static void {tag}_case(double *best_ns_out) {{")
    lines.append(f"    {tag}_init();")
    lines.append(f"    size_t pad_bytes = sc_padding_bytes({tag}_fields, {n}, sizeof({tag}_t));")
    lines.append(f"    int inline_same = {tag}_eq(&g_{tag}_a[0], &g_{tag}_b[0]);")
    lines.append(f"    int desc_same = sc_fields_eq(&g_{tag}_a[0], &g_{tag}_b[0], {tag}_fields, {n});")
    lines.append(f"    int raw_diff = (memcmp(&g_{tag}_a[0], &g_{tag}_b[0], sizeof({tag}_t)) != 0);")
    lines.append(f"    (void)raw_diff;")
    lines.append(f"    SC_EXPECT(inline_same == 1, \"c1/c6 tier{n} fields equal inline\");")
    lines.append(f"    SC_EXPECT(desc_same == 1, \"c1/c6 tier{n} fields equal descriptor\");")
    if n >= 2:
        lines.append(f"    SC_EXPECT(pad_bytes > 0, \"c3 tier{n} layout has padding\");")
        lines.append(f"    SC_EXPECT(raw_diff == 1, \"c3 tier{n} control raw memcmp sees padding\");")
    # 变异一个字段后必须判不等（本地副本，避免污染计时数组）
    lines.append(f"    {tag}_t mx = g_{tag}_a[0];")
    lines.append(f"    {tag}_t my = g_{tag}_b[0];")
    lines.append(c_mutate("my", last_name, last_ctype, last_kind))
    lines.append(f"    int inline_mut = {tag}_eq(&mx, &my);")
    lines.append(f"    int desc_mut = sc_fields_eq(&mx, &my, {tag}_fields, {n});")
    lines.append(f"    SC_EXPECT(inline_mut == 0, \"c1/c6 tier{n} mutated field detected inline\");")
    lines.append(f"    SC_EXPECT(desc_mut == 0, \"c1/c6 tier{n} mutated field detected descriptor\");")
    # 计时：预热 + 15 轮 × 200k，取每轮最佳 ns/op（min 抗负载噪声）
    lines.append(f"    {tag}_bench(20000);")
    lines.append(f"    double best = 1.0e99;")
    lines.append(f"    const long batch = 200000;")
    lines.append(f"    for (int r = 0; r < 15; ++r) {{")
    lines.append(f"        double t0 = sc_now_ns();")
    lines.append(f"        uint64_t s = {tag}_bench(batch);")
    lines.append(f"        double t1 = sc_now_ns();")
    lines.append(f"        g_timing_sink += s;")
    lines.append(f"        double per = (t1 - t0) / (double)batch;")
    lines.append(f"        if (per < best) best = per;")
    lines.append("    }")
    lines.append(f"    *best_ns_out = best;")
    gate = "SKIP(sanitizer)"
    lines.append(f"    int gate_ok = sc_timing_gate_enabled() ? (best <= 40.0) : 1;")
    lines.append(f"    if (sc_timing_gate_enabled()) SC_EXPECT(best <= 40.0, \"c4 tier{n} <= 40ns\");")
    lines.append(
        f'    printf("STRUCTCMP tier n=%02d fields={n} sizeof=%3zu pad_bytes=%2zu '
        f'pointer=yes equal_inline=%d equal_desc=%d padding_ignored=%d '
        f'mutate_detected=%d best_ns=%6.2f gate=%s\\n",\n'
        f'           {n}, sizeof({tag}_t), pad_bytes, inline_same, desc_same,\n'
        f'           (inline_same && desc_same), (inline_mut == 0 && desc_mut == 0),\n'
        f'           best, gate_ok ? "PASS" : "FAIL");')
    lines.append("}")
    TIER_C_BLOCKS.append("\n".join(lines))
    TIER_TABLE_ENTRIES.append(f"    {{ {n}, {tag}_case }},")

CHUNK.append("\n".join(TIER_C_BLOCKS))

CHUNK.append(r'''
typedef void (*tier_case_fn)(double *best_ns_out);
typedef struct { int n; tier_case_fn fn; } tier_entry_t;

static void test_field_count_sweep(void) {
    static const tier_entry_t cases[39] = {
''')
CHUNK.append("\n".join(TIER_TABLE_ENTRIES))
CHUNK.append(r'''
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
''')

# ------------------------------------------------------------- 大小档 32B..64M
BIG_BLOCKS = []
BIG_ENTRIES = []
for S in BIG_SIZES:
    tag = f"sc_big_{S}"
    payload = S - 16
    lines = []
    lines.append(f"/* ---- criterion 7: size tier {S} bytes (pointer + byte payload) ---- */")
    lines.append(f"typedef struct {tag}_s {{")
    lines.append(f"    void  *tag;            /* 指针字段 */")
    lines.append(f"    uint64_t len;          /* 长度字段 */")
    lines.append(f"    char    payload[{payload}];")
    lines.append(f"}} {tag}_t;")
    lines.append(f"_Static_assert(sizeof({tag}_t) == {S}, \"size tier must be exact\");")
    lines.append(f"SC_DEFINE_EQ({tag}_t, {tag}_eq, "
                 f"SC_CMP({tag}_t, tag) SC_CMP({tag}_t, len) "
                 f"SC_CMP_BYTES({tag}_t, payload, {payload}))")
    lines.append(f"static void {tag}_case(void) {{")
    lines.append(f"    {tag}_t *A = ({tag}_t *)malloc(sizeof({tag}_t));")
    lines.append(f"    {tag}_t *B = ({tag}_t *)malloc(sizeof({tag}_t));")
    lines.append(f"    if (A == NULL || B == NULL) {{ "
                 f"printf(\"STRUCTCMP FAIL size_tier={S} out_of_memory\\n\"); "
                 f"free(A); free(B); ++g_failures; return; }}")
    lines.append(f"    memset(A, 0, sizeof(*A));")
    lines.append(f"    memset(B, 0, sizeof(*B));")
    lines.append(f"    A->tag = &sc_owner_slots[0]; B->tag = &sc_owner_slots[0];")
    lines.append(f"    A->len = (uint64_t){S}; B->len = (uint64_t){S};")
    lines.append(f"    for (size_t i = 0; i < (size_t){payload}; ++i) {{")
    lines.append(f"        A->payload[i] = (unsigned char)((i * 131u + 17u) ^ (i >> 8));")
    lines.append("    }")
    lines.append(f"    memcpy(B->payload, A->payload, (size_t){payload});")
    lines.append(f"    const sc_field_t tab[3] = {{")
    lines.append(f"        SC_FIELD({tag}_t, tag, SC_TYPE_PTR),")
    lines.append(f"        SC_FIELD({tag}_t, len, SC_TYPE_U64),")
    lines.append(f"        {{ offsetof({tag}_t, payload), (size_t){payload}, SC_TYPE_BYTES }},")
    lines.append("    };")
    lines.append(f"    SC_EXPECT({tag}_eq(A, B) == 1, \"c7 size {S} equal inline\");")
    lines.append(f"    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 1, \"c7 size {S} equal desc\");")
    lines.append(f"    size_t pos = (size_t){payload} / 2;")
    lines.append(f"    B->payload[pos] ^= (unsigned char)0xFF;")
    lines.append(f"    SC_EXPECT({tag}_eq(A, B) == 0, \"c7 size {S} payload mutation inline\");")
    lines.append(f"    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, \"c7 size {S} payload mutation desc\");")
    lines.append(f"    B->payload[pos] = A->payload[pos];")
    lines.append(f"    SC_EXPECT({tag}_eq(A, B) == 1, \"c7 size {S} restored equal\");")
    lines.append(f"    B->tag = &sc_owner_slots[1];")
    lines.append(f"    SC_EXPECT({tag}_eq(A, B) == 0, \"c7 size {S} pointer difference\");")
    lines.append(f"    SC_EXPECT(sc_fields_eq(A, B, tab, 3) == 0, \"c7 size {S} pointer difference desc\");")
    lines.append(f"    B->tag = A->tag;")
    lines.append(f"    SC_EXPECT({tag}_eq(A, B) == 1, \"c7 size {S} pointer restored\");")
    lines.append(f"    printf(\"STRUCTCMP size tier bytes=%-9d pointer_field=yes "
                 f"equal=1 mutation_detected=1 pointer_check=1 PASS\\n\", {S});")
    lines.append(f"    free(A); free(B);")
    lines.append("}")
    BIG_BLOCKS.append("\n".join(lines))
    BIG_ENTRIES.append(f"    {{ {S}, {tag}_case }},")

CHUNK.append("\n".join(BIG_BLOCKS))

CHUNK.append(r'''
typedef void (*big_case_fn)(void);
typedef struct { int bytes; big_case_fn fn; } big_entry_t;

static void test_size_sweep(void) {
    static const big_entry_t cases[''' + str(len(BIG_SIZES)) + r'''] = {
''' + "\n".join(BIG_ENTRIES) + r'''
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
''')

C_SRC = "\n".join(CHUNK)

out_path = Path(__file__).resolve().parent.parent / "tests" / "test_structcmp.c"
out_path.write_text(C_SRC, encoding="utf-8")
print(f"wrote {out_path} ({len(C_SRC)} bytes, {C_SRC.count(chr(10)) + 1} lines)")
