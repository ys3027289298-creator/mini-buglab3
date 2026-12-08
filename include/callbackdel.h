#include <stddef.h>
#define CMAX 8

typedef void (*cb_fn)(int id, void *ctx);

typedef struct {
    cb_fn fn[CMAX];
    void *ctx[CMAX];
    int   n;
} cbs_t;

void cbs_init(cbs_t *c);
int  cbs_add(cbs_t *c, cb_fn fn, void *ctx);
void cbs_fire(cbs_t *c, int id);
