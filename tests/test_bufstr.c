#include <stdio.h>
#include <string.h>
#include "bufstr.h"

int main(void) {
    setbuf(stdout, NULL);
    unsigned char in[8] = {65, 0, 66, 200, 67, 68, 69, 70};
    char out[8];
    memset(out, 0, sizeof out);
    int n = to_printable(in, sizeof in, out, sizeof out);
    printf("bufstr: n=%d out='%s'\n", n, out);
    return 0;
}
