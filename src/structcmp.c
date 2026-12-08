#include "structcmp.h"

#include <string.h>

int person_eq(const person_t *a, const person_t *b) {
    /* 直接比指针，不是比内容 */
    return a == b;
}
