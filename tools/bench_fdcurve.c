/* 十万次批读的描述符数曲线。
 *
 * 场景对齐线上：每次批读 1~3 个配置，且每隔若干批混入一个“读不了”的输入
 * （目录），专门压失败关闭路径 —— 旧实现正是在这条路径上泄漏描述符。
 *
 * 采样 /proc/self/fd 的条目数，输出 CSV：iter,fds,handles
 * 判定：末次采样回到起点附近，且进程常驻描述符 <= 200。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include "fdleak.h"
#ifdef NEW_API
#include "fdlife.h"
#endif

#define ITERS 100000
#define SAMPLE_EVERY 1000

static int count_fd(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) if (e->d_name[0] != '.') n++;
    closedir(d);
    return n;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *dir = argc > 1 ? argv[1] : "/tmp/buglab_curve";
    char p0[160], p1[160], p2[160];
    snprintf(p0, sizeof p0, "%s/cfg_0", dir);
    snprintf(p1, sizeof p1, "%s/cfg_1", dir);
    snprintf(p2, sizeof p2, "%s/cfg_2", dir);
    for (int i = 0; i < 3; i++) {
        char path[160];
        snprintf(path, sizeof path, "%s/cfg_%d", dir, i);
        int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (fd >= 0) { ssize_t w = write(fd, "k=v\n", 4); (void)w; close(fd); }
    }
    /* 读不了的输入：用目录 */
    const char *unreadable = "/tmp";

    static char buf[64];
    const char *paths[3];
    int start = count_fd();
#ifdef NEW_API
    /* 不显式 init，验证默认即可用 */
#endif
    printf("iter,fds,handles\n");
    for (int it = 1; it <= ITERS; it++) {
        int n = (it % 3) + 1;               /* 1~3 个配置 */
        paths[0] = p0;
        paths[1] = p1;
        paths[2] = p2;
        if (it % 7 == 0) paths[1] = unreadable;   /* 每 7 批一次读失败 */
#ifdef NEW_API
        read_many_stats_t st;
        (void)read_many(paths, n, buf, sizeof buf, &st);
#else
        (void)read_many(paths, n, buf, sizeof buf);
#endif
        if (it % SAMPLE_EVERY == 0) {
#ifdef NEW_API
            printf("%d,%d,%u\n", it, count_fd(), fdlife_live());
#else
            printf("%d,%d,%d\n", it, count_fd(), -1);
#endif
        }
    }
    int end = count_fd();
    printf("start_fds=%d end_fds=%d\n", start, end);
#ifdef NEW_API
    printf("capacity=%u live=%u open_failures=%lu\n",
           fdlife_capacity(), fdlife_live(), fdlife_open_failures());
#endif
    return 0;
}
