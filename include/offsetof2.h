#ifndef OFFSETOF2_H
#define OFFSETOF2_H

#include <stddef.h>

/* 协议表规定 big_t 序列化后固定为 16 字节。
 * 这个宏是协议的一部分，不跟随编译器布局变化。 */
#define BIG_PROTO_BYTES 16u

typedef struct {
    char tag;
    int  a;
    long b;
} big_t;

/* 编译期把结构体字节数钉在协议表的 16 字节上：
 * 以后再加字段，这里先报错，而不是让线上线格式悄悄变宽。 */
_Static_assert(sizeof(big_t) == BIG_PROTO_BYTES,
               "big_t 的字节数必须与协议表一致（16 字节）");

/* 取字段 b 的地址：偏移由编译器通过 offsetof 给出 */
long *get_b(void *base);
/* 取字段 a 的地址：偏移由编译器通过 offsetof 给出 */
int *get_a(void *base);

#endif
