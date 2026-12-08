#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "serialize.h"

/* 字段地址的对齐检查：单独一份结果，不与往返比对合并。
 * 表里每个字段的 offsetof 偏移必须满足该字段类型要求的对齐；
 * 结构体里每个字段的实际地址也必须对齐。 */
int main(void) {
    setbuf(stdout, NULL);
    int failures = 0;

    for (size_t i = 0; i < SER_FIELD_COUNT; i++) {
        size_t off = ser_fields[i].offset;
        size_t al = ser_fields[i].align;
        int ok = al != 0 && off % al == 0;
        if (!ok) failures++;
        printf("serialize-align: table %-6s off=%zu align=%zu misalign=%zu %s\n",
               ser_fields[i].name, off, al, al ? off % al : 0, ok ? "ok" : "FAIL");
    }

    big_t rec;
    memset(&rec, 0, sizeof rec);
    struct { const char *name; const void *addr; size_t align; } f[] = {
        { "tag", &rec.tag, _Alignof(char) },
        { "a",   &rec.a,   _Alignof(int)  },
        { "b",   &rec.b,   _Alignof(long) },
    };
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++) {
        uintptr_t a = (uintptr_t)f[i].addr;
        int ok = f[i].align != 0 && a % f[i].align == 0;
        if (!ok) failures++;
        printf("serialize-align: addr  %-6s align=%zu misalign=%zu %s\n",
               f[i].name, f[i].align, f[i].align ? a % f[i].align : 0,
               ok ? "ok" : "FAIL");
    }

    printf("serialize-align: %s (%d failures)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}
