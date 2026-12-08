#include <stddef.h>
/* 把源串拷进定长字段，超长截断。 */
typedef struct {
    char name[12];
    int  id;
} rec2_t;

int rec2_set(rec2_t *r, const char *name, int id);
const char *rec2_name(const rec2_t *r);
