#include <stdio.h>
#include "pathjoin.h"

int main(void) {
    setbuf(stdout, NULL);
    char out[16];
    const char *dir = "/var/lib/some_really_long_directory_name";
    const char *name = "a_really_long_file_name.log";
    int r = join_path(out, sizeof out, dir, name);
    printf("pathjoin: r=%d out='%s'\n", r, out);
    return 0;
}
