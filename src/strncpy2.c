#include "strncpy2.h"

#include <string.h>

int rec2_set(rec2_t *r, const char *name, int id) {
    /* strncpy 在源串不短于 n 时不补结尾符 */
    strncpy(r->name, name, sizeof r->name);
    r->id = id;
    return 1;
}

const char *rec2_name(const rec2_t *r) {
    return r->name;
}
