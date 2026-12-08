#ifndef SPRINTF2_H
#define SPRINTF2_H

#include <stddef.h>

/* 把一条记录格式化成一行文本："%d,%s,%.3f"。 */
typedef struct {
    int id;
    const char *name;
    double score;
} row_t;

/*
 * 容量受限的单行格式化（新语义）。
 *
 *  - 只向 out[0 .. cap-1] 写入，内容最多 cap-1 个字节，
 *    并始终在末尾补一个 '\0'（cap == 0 时不写任何字节）。
 *    容量一到就停止，绝不会写出调用方缓冲。
 *  - 返回值是“实际写入的内容字节数”（不含结尾 NUL，等于返回后
 *    strlen(out)），不再是格式化函数给出的期望长度。
 *  - 短记录（完整行长度 < cap）的输出与旧实现
 *    sprintf(out, "%d,%s,%.3f", ...) 逐字节一致。
 *  - 返回 -1 仅表示非法参数（r 为 NULL，或 cap > 0 时 out 为 NULL）。
 *    超长截断不是错误：返回截断后实际写入的字节数。
 */
int row_format(const row_t *r, char *out, size_t cap);

/*
 * 同 row_format，并额外报告是否发生了截断（完整行放不下）。
 * truncated 可为 NULL。整个过程只做一遍格式化。
 */
int row_format_ex(const row_t *r, char *out, size_t cap, int *truncated);

#endif /* SPRINTF2_H */
