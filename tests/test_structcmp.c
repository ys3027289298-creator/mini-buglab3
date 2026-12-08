#include <stdio.h>
#include <string.h>
#include "structcmp.h"

int main(void) {
    setbuf(stdout, NULL);
    person_t a, b;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    strcpy(a.name, "alice");
    a.age = 30;
    strcpy(b.name, "alice");
    b.age = 30;
    printf("structcmp: same content, eq=%d (expect 1)\n", person_eq(&a, &b));
    printf("structcmp: self, eq=%d\n", person_eq(&a, &a));
    return 0;
}
