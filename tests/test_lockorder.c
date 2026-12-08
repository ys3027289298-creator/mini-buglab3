#include <stdio.h>
#include "lockorder.h"

int main(void) {
    setbuf(stdout, NULL);
    two_locks_t t;
    two_init(&t);
    printf("lockorder: before nested\n");
    nest_locked(&t);
    printf("lockorder: after nested\n");
    return 0;
}
