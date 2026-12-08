#include <stdio.h>
#include "sprintf2.h"

int main(void) {
    setbuf(stdout, NULL);
    row_t r = {42, "a_reasonably_long_name_for_testing", 3.14159};
    char small[8];
    int n = row_format(&r, small, sizeof small);
    printf("sprintf2: wrote=%d cap=%zu\n", n, sizeof small);
    printf("sprintf2: out='%s'\n", small);
    return 0;
}
