/* 失败路径两类输入探针。
 *   argv[1] = open_fail  路径不存在（open 失败）
 *   argv[1] = read_fail  目录（open 成功、read 失败）
 * 每类跑 1000 轮、每轮 3 个输入（1 个失败 + 2 个正常），前后采样描述符数。
 */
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

static void mk(const char *p) {
    int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd >= 0) { ssize_t w = write(fd, "k=v\n", 4); (void)w; close(fd); }
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    if (argc < 2) return 2;
    mk("/tmp/fp_ok1");
    mk("/tmp/fp_ok2");
    const char *paths[3];
    paths[0] = "/tmp/fp_ok1";
    paths[2] = "/tmp/fp_ok2";
    if (strcmp(argv[1], "open_fail") == 0) {
        paths[1] = "/tmp/fp_does_not_exist";
    } else if (strcmp(argv[1], "read_fail") == 0) {
        paths[1] = "/tmp";
    } else {
        return 2;
    }

    static char buf[64];
    int before = count_fd();
    int last_ok = -1, last_open = -1, last_read = -1;
    for (int r = 0; r < 1000; r++) {
#ifdef NEW_API
        read_many_stats_t st;
        (void)read_many(paths, 3, buf, sizeof buf, &st);
        last_ok = st.ok; last_open = st.open_failed; last_read = st.read_failed;
#else
        last_ok = read_many(paths, 3, buf, sizeof buf);
#endif
    }
    int after = count_fd();
    printf("%s: before=%d after=%d delta=%d ok=%d open_failed=%d read_failed=%d\n",
           argv[1], before, after, after - before, last_ok, last_open, last_read);
    return 0;
}
