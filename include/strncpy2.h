#include <stddef.h>
/* 把源串拷进定长字段，超长截断。
 * 写：先清零整段，最多拷 11 字节，始终带结尾符。
 * 读：只按结尾符读（rec2_name 返回 C 字符串），不按长度读。
 * 结构体 16 字节，按数组存，布局不可变。 */
typedef struct {
    char name[12];
    int  id;
} rec2_t;

int rec2_set(rec2_t *r, const char *name, int id);
const char *rec2_name(const rec2_t *r);
