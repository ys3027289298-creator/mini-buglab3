#include <stddef.h>
/* 把一条记录格式化成一行文本。 */
typedef struct {
    int id;
    const char *name;
    double score;
} row_t;

/* 返回写入的字符数，缓冲不够返回 -1 */
int row_format(const row_t *r, char *out, size_t cap);
