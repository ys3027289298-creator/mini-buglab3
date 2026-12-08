#ifndef DANGLING_H
#define DANGLING_H

#include <stddef.h>

/* 一个简单的字符串容器。
 *
 * 生命周期契约（重做后）：
 *  - box_set() 写入以 '\0' 结尾的字符串；容器存活期间 box_get() 返回
 *    内部缓冲指针，内容与写入完全一致。
 *  - box_free() 释放内部缓冲后立即把指针置为 NULL、长度清零；
 *    释放之后容器处于“空”状态，不再持有任何有效内存。
 *  - box_get() 读取之前必须判空：容器为空或已释放时返回 NULL，
 *    调用方必须检查返回值，严禁直接解引用（否则就是释放后读旧内容）。
 */
typedef struct {
    char *s;
    size_t n;
} strbox_t;

void box_init(strbox_t *b);
int  box_set(strbox_t *b, const char *s);
void box_free(strbox_t *b);

/* 存活：返回内部字符串指针（非 NULL）；已释放或尚未写入：返回 NULL。 */
const char *box_get(const strbox_t *b);

#endif /* DANGLING_H */
