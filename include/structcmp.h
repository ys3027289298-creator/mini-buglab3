#ifndef STRUCTCMP_H
#define STRUCTCMP_H

#include <stddef.h>
#include <string.h>

/*
 * structcmp —— 服务端去重路径使用的结构体相等判定。
 *
 * 背景：对结构体存储区做逐字节 memcmp（或直接比较结构体指针）会把
 *   - 编译器插入的填充字节（padding，内容常是栈/堆残留）
 *   - 指针字段的地址位
 *   - 浮点的 -0.0 / NaN 位模式
 * 当成不等的依据，于是“每个字段都相同”的记录也可能被判为不同，
 * 同一批记录整块比较通过率随机、且永远不会越界报错。
 *
 * 本模块的判定语义与“把每个字段单独比一遍”的参考实现严格一致：
 *   1. 只比较显式声明的真实字段，填充字节从不读取；
 *   2. 整数与指针按标量值比较（指针比较的是地址值，即字段本身的值；
 *      两个记录共享同一指针值时该字段相等，是否深入比较指向的内容
 *      由调用方/规范化（intern）负责）；
 *   3. float/double 用 C 标量 == 语义（NaN != NaN、-0.0 == +0.0），
 *      不按位比较；
 *   4. char 数组等定长字节字段按内容 memcmp。
 *
 * 提供两层接口：
 *   - sc_fields_eq()：运行时字段描述符表，适合布局动态/通用的场景；
 *   - SC_DEFINE_EQ() 等宏：为固定结构体生成 static inline 直列比较
 *     函数，无描述符遍历与间接调用开销，小结构体单次比较可达纳秒级。
 */

/* 原始业务记录：人（去重批次中的一条记录）。 */
typedef struct {
    char name[16];
    int  age;
} person_t;

/* 判断两个人是否为同一人：逐字段比较 name 与 age 的内容。
 * 两个不同存储的 person_t，只要 name/age 相同即返回 1；
 * 不比较结构体地址，也不比较结构体填充字节。 */
int person_eq(const person_t *a, const person_t *b);

/* ------------------------------------------------------------------ */
/* 第一层：运行时字段描述符引擎                                         */
/* ------------------------------------------------------------------ */

typedef enum {
    SC_TYPE_I8 = 0,  /* int8_t   */
    SC_TYPE_I16,     /* int16_t  */
    SC_TYPE_I32,     /* int32_t  */
    SC_TYPE_I64,     /* int64_t  */
    SC_TYPE_U8,      /* uint8_t  */
    SC_TYPE_U16,     /* uint16_t */
    SC_TYPE_U32,     /* uint32_t */
    SC_TYPE_U64,     /* uint64_t */
    SC_TYPE_PTR,     /* 任意对象/函数指针：按地址值 == */
    SC_TYPE_F32,     /* float：标量 == */
    SC_TYPE_F64,     /* double：标量 == */
    SC_TYPE_BYTES    /* 定长原始字节字段（char 数组等），用 f->bytes */
} sc_type_t;

typedef struct sc_field {
    size_t offset;  /* 字段在结构体中的偏移，用 offsetof(T, field) */
    size_t bytes;   /* SC_TYPE_BYTES 时为字节长度；标量类型可填 sizeof  */
    sc_type_t type; /* 字段类型 */
} sc_field_t;

/* 按 fields 描述的字段依次比较 a、b。
 * 返回 1 当且仅当所有字段都相等；任一一对字段不等立即返回 0。
 * 比较过程只触碰描述符覆盖的字段区间，填充字节完全不参与。
 * 若 a == b（同一存储）直接返回 1；nfields == 0 视为空记录相等。
 * 其余情形 a/b/fields 不得为 NULL。 */
int sc_fields_eq(const void *a, const void *b,
                 const sc_field_t *fields, size_t nfields);

/* 描述符构造辅助：
 *   SC_FIELD(T, f, SC_TYPE_I32)            -> { offsetof(T,f), sizeof, type }
 *   SC_FIELD_BYTES(T, f, len)             -> 定长字节字段 */
#define SC_FIELD(STRUCT, FIELD, TYPE)                                                 \
    { offsetof(STRUCT, FIELD), sizeof(((const STRUCT *)0)->FIELD), (TYPE) }
#define SC_FIELD_BYTES(STRUCT, FIELD, LEN)                                           \
    { offsetof(STRUCT, FIELD), (size_t)(LEN), SC_TYPE_BYTES }

/* 通用入口的语义化别名，方便去重框架按“字段表相等”调用。 */
static inline int struct_fields_equal(const void *a, const void *b,
                                      const sc_field_t *fields, size_t nfields) {
    return sc_fields_eq(a, b, fields, nfields);
}

/* ------------------------------------------------------------------ */
/* 第二层：编译期直列比较宏（固定结构体的高速整块比较）                 */
/* ------------------------------------------------------------------ */

/* 一个标量字段的比较片段：适用于整数、指针、float/double，
 * 全部使用 C 的 == 语义（与逐字段比较完全一致）。 */
#define SC_CMP(STRUCT, FIELD)                                                        \
    && ((const STRUCT *)(sc_a_))->FIELD == ((const STRUCT *)(sc_b_))->FIELD

/* 一个定长数组/字节字段的比较片段：按内容比较 LEN 字节。 */
#define SC_CMP_BYTES(STRUCT, FIELD, LEN)                                             \
    && (memcmp(((const STRUCT *)(sc_a_))->FIELD,                                     \
               ((const STRUCT *)(sc_b_))->FIELD, (size_t)(LEN)) == 0)

/* 为结构体 STRUCT 生成名为 NAME 的 static inline 相等函数：
 *
 *   typedef struct { int id; void *owner; double score; char tag[8]; } rec_t;
 *   SC_DEFINE_EQ(rec_t, rec_eq,
 *       SC_CMP(rec_t, id)
 *       SC_CMP(rec_t, owner)
 *       SC_CMP(rec_t, score)
 *       SC_CMP_BYTES(rec_t, tag, 8))
 *
 * 生成：static inline int rec_eq(const rec_t *sc_a_, const rec_t *sc_b_)
 * 字段按列出顺序短路比较；任意字段不等立即返回 0，全部相等返回 1。
 * 因为是编译期展开的直列代码，没有描述符遍历、没有间接调用，
 * 39 个字段的小结构体在优化构建下单次比较为数十纳秒量级。 */
#define SC_DEFINE_EQ(STRUCT, NAME, ...)                                              \
    static inline int NAME(const STRUCT *sc_a_, const STRUCT *sc_b_) {               \
        if (sc_a_ == sc_b_) return 1;                                                \
        return 1 __VA_ARGS__;                                                        \
    }

#endif /* STRUCTCMP_H */
