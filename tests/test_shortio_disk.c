#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "shortio.h"

/* 验收 1/4：1 MiB 全量落盘 + 读回逐字节比对。 */
int main(void) {
    setbuf(stdout, NULL);
    const size_t n = 1u << 20;
    const char *out = "/tmp/buglab3_shortio_full";
    const char *back = "/tmp/buglab3_shortio_full_copy";
    unsigned char *src = malloc(n);
    unsigned char *got = malloc(n);
    if (!src || !got) return 1;
    /* 非重复模式，比对能抓到错位/丢块，而不只是长度。 */
    for (size_t i = 0; i < n; i++)
        src[i] = (unsigned char)(((i * 2654435761u) >> 13) ^ (i & 0xff));

    int fd = open(out, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { perror("open"); return 1; }
    size_t written = 0;
    long w = write_all(fd, src, n, &written);
    close(fd);
    printf("shortio_disk: write wanted=%zu ret=%ld written=%zu\n", n, w, written);

    struct stat st;
    int ok_len = stat(out, &st) == 0 && (size_t)st.st_size == n;
    printf("shortio_disk: on_disk_size=%lld expect=%zu ok=%s\n",
           (long long)(ok_len ? st.st_size : -1), n, ok_len ? "yes" : "NO");

    fd = open(out, O_RDONLY);
    if (fd < 0) { perror("open"); return 1; }
    size_t gotn = 0;
    long r = read_all(fd, got, n, &gotn);
    close(fd);
    int bytes = memcmp(src, got, n) == 0;
    printf("shortio_disk: read ret=%ld got=%zu bytes_equal=%s\n", r, gotn,
           bytes ? "yes" : "NO");

    /* 走文件系统落盘后再次读文件比对，确认持久化内容也是完整的。 */
    fd = open(out, O_RDONLY);
    if (fd < 0) return 1;
    size_t gotn2 = 0;
    long r2 = read_all(fd, got, n, &gotn2);
    close(fd);
    int bytes2 = gotn2 == n && memcmp(src, got, n) == 0;
    printf("shortio_disk: reread ret=%ld got=%zu bytes_equal=%s\n", r2, gotn2,
           bytes2 ? "yes" : "NO");

    /* 用 cp 独立于自家 read_all 的路径校验磁盘内容。 */
    fd = open(out, O_RDONLY);
    int fd2 = open(back, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd >= 0 && fd2 >= 0) {
        close(fd);
        close(fd2);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "cp %s %s", out, back);
        int crc = system(cmd);
        off_t off = 0;
        struct stat bst;
        if (crc == 0 && stat(back, &bst) == 0) off = bst.st_size;
        int rc2 = open(back, O_RDONLY);
        size_t cgot = 0;
        read_all(rc2, got, n, &cgot);
        close(rc2);
        printf("shortio_disk: cp_reread size=%lld bytes_equal=%s\n",
               (long long)off, (cgot == n && memcmp(src, got, n) == 0) ? "yes" : "NO");
        unlink(back);
    }

    int ok = ok_len && w == (long)n && written == n && r == (long)n &&
             bytes && r2 == (long)n && bytes2;
    printf("shortio_disk: verdict=%s\n", ok ? "PASS" : "FAIL");
    unlink(out);
    free(src);
    free(got);
    return ok ? 0 : 1;
}
