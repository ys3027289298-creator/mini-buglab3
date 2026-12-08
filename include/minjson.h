#ifndef MINJSON_H
#define MINJSON_H

#include <stddef.h>
#include <stdio.h>

/* 极简 JSON 树：只覆盖配置接口用到的对象/字符串/数字/布尔/null。
 * 输入来自本地接口与验收驱动（受控数据），但解析器对畸形输入返回 NULL。 */

typedef enum {
    J_NULL = 0,
    J_BOOL,
    J_NUM,
    J_STR,
    J_OBJ,
    J_ARR
} jtype_t;

typedef struct jval {
    jtype_t type;
    int boolean;
    double number;
    char *str; /* J_STR：解码后的 UTF-8 文本 */
    struct jpair {
        char *key;
        struct jval *val;
    } *pairs;
    size_t npairs, pair_cap;
    struct jval **items;
    size_t nitems, item_cap;
} jval_t;

/* 解析 [text, text+len)；失败返回 NULL（可能部分分配，调用方无需处理）。 */
jval_t *json_parse(const char *text, size_t len);
void json_free(jval_t *v);

/* 对象按键查找；非对象或不存在返回 NULL。 */
const jval_t *json_obj_get(const jval_t *obj, const char *key);

/* J_STR 返回解码后字符串；其他类型返回 NULL。 */
const char *json_str(const jval_t *v);

/* 紧凑序列化（malloc，调用方 free）；失败返回 NULL。 */
char *json_dump(const jval_t *v);

/* 把字符串转义进已打开的 FILE*（供日志/响应拼 JSON 用）。 */
void json_write_escaped(FILE *out, const char *s);

#endif /* MINJSON_H */
