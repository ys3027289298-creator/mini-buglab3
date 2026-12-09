#include "structcmp.h"

#include <stdint.h>
#include <string.h>

/* 人员记录：逐字段内容比较。
 * name 是内联字符数组，按字符串内容比较（同时保证 '\0' 之后的残留
 * 字节不影响结果——strcmp 只看有效字符串）；age 是普通标量。
 * 不使用 memcmp 比较整个 person_t：name[16] 与 age 之间在本布局下
 * 虽无填充，但该写法对任何布局都安全，且语义就是“每个字段单独比”。 */
int person_eq(const person_t *a, const person_t *b) {
    if (a == b) {
        return 1;
    }
    if (a == NULL || b == NULL) {
        return 0;
    }
    return strcmp(a->name, b->name) == 0 && a->age == b->age;
}

/* 读取一个字段并按其类型比较。
 * 统一通过 memcpy 取值：既避免未对齐访问，也避免严格别名违规；
 * 对定宽标量，编译器会把小 memcpy 折叠成一条对齐/非对齐加载。 */
static int field_value_equal(const char *pa, const char *pb,
                             sc_type_t type, size_t byte_len) {
    switch (type) {
    case SC_TYPE_I8: {
        int8_t x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_I16: {
        int16_t x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_I32: {
        int32_t x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_I64: {
        int64_t x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_U8: {
        uint8_t x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_U16: {
        uint16_t x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_U32: {
        uint32_t x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_U64: {
        uint64_t x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_PTR: {
        const void *x, *y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_F32: {
        float x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        /* 刻意使用标量 ==：与逐字段比较、与去重 oracle 同语义，
         * 因此 NaN 互不等、-0.0 与 +0.0 相等。 */
        return x == y;
    }
    case SC_TYPE_F64: {
        double x, y;
        memcpy(&x, pa, sizeof x);
        memcpy(&y, pb, sizeof y);
        return x == y;
    }
    case SC_TYPE_BYTES:
        return memcmp(pa, pb, byte_len) == 0;
    }
    /* 未知类型无法按字段语义比较，保守判不等（不应在正确构造的表中出现）。 */
    return 0;
}

int sc_fields_eq(const void *a, const void *b,
                 const sc_field_t *fields, size_t nfields) {
    if (a == b) {
        return 1;
    }
    if (a == NULL || b == NULL || (fields == NULL && nfields != 0)) {
        return 0;
    }
    for (size_t i = 0; i < nfields; ++i) {
        const sc_field_t *f = &fields[i];
        const char *pa = (const char *)a + f->offset;
        const char *pb = (const char *)b + f->offset;
        if (!field_value_equal(pa, pb, f->type, f->bytes)) {
            return 0;
        }
    }
    return 1;
}
