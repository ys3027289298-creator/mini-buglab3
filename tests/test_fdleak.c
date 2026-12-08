#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include "fdleak.h"

static int count_fd(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) if (e->d_name[0] != '.') n++;
    closedir(d);
    return n;
}

int main(void) {
    setbuf(stdout, NULL);
    static char names[16][32];
    const char *paths[16];
    for (int i = 0; i < 16; i++) {
        snprintf(names[i], sizeof names[i], "/tmp/buglab3_g_%d", i);
        int fd = open(names[i], O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (fd >= 0) { write(fd, "hello", 5); close(fd); }
        paths[i] = names[i];
    }
    /* 用目录当文件：open 成功，read 失败，泄漏分支才会走到 */
    paths[8] = "/tmp";

    int before = count_fd();
    for (int round = 0; round < 50; round++) read_many(paths, 16, 0, 0);
    int after = count_fd();
    printf("fdleak: before=%d after=%d leaked=%d\n", before, after, after - before);
    return 0;
}
