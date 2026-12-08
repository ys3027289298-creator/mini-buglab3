#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stddef.h>
#include "serialize.h"

static int failures;

static void check_eq(const char *label, size_t got, size_t want) {
    int ok = got == want;
    if (!ok) failures++;
    printf("serialize-field: %-18s got=%zu want=%zu %s\n", label, got, want,
           ok ? "ok" : "FAIL");
}

/* 逐字段往返比对：同一个字段写入前后的值必须完全相等 */
static void roundtrip(const char *label, big_t v) {
    uint8_t wire[BIG_PROTO_BYTES];
    big_t back;
    memset(&back, 0xAA, sizeof back);

    size_t n = big_pack(&v, wire);
    if (n != BIG_PROTO_BYTES) { failures++; printf("serialize-field: %s pack len=%zu\n", label, n); }
    big_unpack(&back, wire);

    int ok = back.tag == v.tag && back.a == v.a && back.b == v.b;
    if (!ok) failures++;
    printf("serialize-field: %-18s tag=%d/%d a=%d/%d b=%ld/%ld %s\n",
           label, (int)v.tag, (int)back.tag, v.a, back.a, v.b, back.b,
           ok ? "ok" : "FAIL");
}

int main(void) {
    setbuf(stdout, NULL);
    if (SER_FIELD_COUNT != 3) { printf("serialize-field: bad count\n"); return 1; }

    big_t v1 = { 'Q', 0x01020304, 0x1122334455667788L };
    big_t v2 = { 'z', -12345, -99L };
    big_t v3 = { 0, 0, 0 };
    roundtrip("positives", v1);
    roundtrip("negatives", v2);
    roundtrip("zeros", v3);
    roundtrip("min-int", (big_t){ 'm', INT32_MIN, INT64_MIN });
    roundtrip("max-int", (big_t){ 'M', INT32_MAX, INT64_MAX });

    /* 协议表里的宽度必须与字段的实际 sizeof 一致 */
    check_eq("tag size", ser_fields[0].size, sizeof(((big_t *)0)->tag));
    check_eq("a size", ser_fields[1].size, sizeof(((big_t *)0)->a));
    check_eq("b size", ser_fields[2].size, sizeof(((big_t *)0)->b));

    /* 随机取值再跑一轮，逐字段比对 */
    unsigned long long seed = 0x9E3779B97F4A7C15ULL;
    int rnd_fail = 0;
    for (int i = 0; i < 100000; i++) {
        seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
        big_t in = { (char)seed, (int)(uint32_t)(seed >> 8),
                     (long)(int64_t)(seed ^ (seed << 32)) };
        uint8_t wire[BIG_PROTO_BYTES];
        big_t out;
        memset(&out, 0x5A, sizeof out);
        big_pack(&in, wire);
        big_unpack(&out, wire);
        if (out.tag != in.tag || out.a != in.a || out.b != in.b) rnd_fail++;
    }
    if (rnd_fail) failures++;
    printf("serialize-field: random cases=100000 mismatches=%d %s\n",
           rnd_fail, rnd_fail ? "FAIL" : "ok");

    printf("serialize-field: %s (%d failures)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}
