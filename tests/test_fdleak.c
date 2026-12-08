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
    /* 用目录当文件：open 成功，read 失败，失败关闭路径才会走到 */
    paths[8] = "/tmp";

    static char buf[64];
    int before = count_fd();
    int last_open = -1, last_read = -1, last_ok = -1;
    for (int round = 0; round < 50; round++) {
        read_many_stats_t st;
        int rc = read_many(paths, 16, buf, sizeof buf, &st);
        last_open = st.open_failed;
        last_read = st.read_failed;
        last_ok = st.ok;
        if (rc != 1) { printf("fdleak: unexpected rc=%d\n", rc); return 1; }
    }
    int after = count_fd();
    printf("fdleak: before=%d after=%d leaked=%d ok=%d open_failed=%d read_failed=%d\n",
           before, after, after - before, last_ok, last_open, last_read);
    return 0;
}
