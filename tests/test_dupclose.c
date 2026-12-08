#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include "dupclose.h"

int main(void) {
    setbuf(stdout, NULL);
    for (int i = 0; i < 500; i++) {
        int saved = redirect_stdout("/tmp/buglab3_redir");
        restore_stdout(saved);
    }
    printf("dupclose: done 500 rounds\n");
    int fd = open("/proc/self/fd", O_RDONLY);
    printf("dupclose: probe fd=%d (if it keeps rising, fds leak)\n", fd);
    return 0;
}
