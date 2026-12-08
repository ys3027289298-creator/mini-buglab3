#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "shortio.h"

struct xfer {
    int fd;
    unsigned char *buf;
    size_t n;
    long got;
};

static void *reader(void *arg) {
    struct xfer *x = arg;
    size_t got = 0;
    long r = read_all(x->fd, x->buf, x->n, &got);
    x->got = (r == (long)got) ? (long)got : r;
    return NULL;
}

int main(void) {
    setbuf(stdout, NULL);
    int rc = 0;
    size_t n = 1u << 20;
    unsigned char *src = malloc(n);
    unsigned char *drain = malloc(n);
    if (!src || !drain) return 1;
    for (size_t i = 0; i < n; i++) src[i] = (unsigned char)((i * 31u + 7u) & 0xffu);

    /* 短写的构造：非阻塞写端 + 没人排空的读端。
     * 旧实现等价于单次 write，返回 64 KiB 这种“正数”，调用方当成功。 */
    int pfd[2];
    if (pipe(pfd) != 0) return 1;
    int fl = fcntl(pfd[1], F_GETFL, 0);
    fcntl(pfd[1], F_SETFL, fl | O_NONBLOCK);
    ssize_t one = write(pfd[1], src, n);
    printf("shortio: wanted=%zu old_single_write=%zd (looks successful)\n", n, one);
    close(pfd[1]);
    close(pfd[0]);
    int old_wrong = one > 0 && (size_t)one < n;
    printf("shortio: old call reported data loss as success: %s\n",
           old_wrong ? "yes (bug)" : "no");
    rc |= !old_wrong;

    /* 同一个非阻塞条件，交给 write_all：写出管道能容纳的那部分后停下，
     * 返回值 -1 + written 告知断点，一个字节都不许丢。 */
    if (pipe(pfd) != 0) return 1;
    fl = fcntl(pfd[1], F_GETFL, 0);
    fcntl(pfd[1], F_SETFL, fl | O_NONBLOCK);
    size_t done = 0;
    long w = write_all(pfd[1], src, n, &done);
    printf("shortio: write_all_ret=%ld written=%zu\n", w, done);
    int partial = w == -1 && done > 0 && done < n;
    printf("shortio: partial write is visible to caller: %s\n",
           partial ? "yes" : "NO");
    rc |= !partial;

    size_t got = 0;
    long r = read_all(pfd[0], drain, done, &got);
    int eq = r == (long)done && got == done && memcmp(src, drain, done) == 0;
    printf("shortio: drained=%zu read_all=%ld bytes_equal=%s\n", got, r,
           eq ? "yes" : "NO");
    rc |= !eq;
    close(pfd[0]);
    close(pfd[1]);

    /* 读端在线：1 MiB 全量搬运必须逐字节一致、write_all 报成功即不少写。 */
    if (pipe(pfd) != 0) return 1;
    struct xfer rd = {pfd[0], drain, n, -1};
    pthread_t th;
    if (pthread_create(&th, NULL, reader, &rd) != 0) return 1;
    size_t done2 = 0;
    long w2 = write_all(pfd[1], src, n, &done2);
    pthread_join(th, NULL);
    int full = w2 == (long)n && done2 == n && rd.got == (long)n &&
               memcmp(src, drain, n) == 0;
    printf("shortio: pipe full transfer wrote=%zu read=%ld bytes_equal=%s\n",
           done2, rd.got, full ? "yes" : "NO");
    rc |= !full;
    close(pfd[0]);
    close(pfd[1]);

    /* 小块写进空管道：必须一次报满，不能少写。 */
    if (pipe(pfd) != 0) return 1;
    fl = fcntl(pfd[1], F_GETFL, 0);
    fcntl(pfd[1], F_SETFL, fl | O_NONBLOCK);
    size_t one_done = 0;
    long w1 = write_all(pfd[1], src, 1024, &one_done);
    printf("shortio: small-chunk requested=1024 ret=%ld written=%zu\n", w1, one_done);
    int bytewise = (w1 == 1024 && one_done == 1024) || (w1 == -1 && one_done > 0);
    printf("shortio: small-chunk success is exact: %s\n", bytewise ? "yes" : "NO");
    rc |= !bytewise;
    close(pfd[0]);
    close(pfd[1]);

    /* 提前 EOF 的短读：read_all 返回已读量而不是出错。 */
    if (pipe(pfd) != 0) return 1;
    ssize_t put = write(pfd[1], "abc", 3);
    close(pfd[1]);
    size_t got2 = 0;
    long r2 = read_all(pfd[0], drain, 1024, &got2);
    int eof_ok = put == 3 && r2 == 3 && got2 == 3;
    printf("shortio: early eof read_all_ret=%ld got=%zu ok=%s\n", r2, got2,
           eof_ok ? "yes" : "NO");
    rc |= !eof_ok;
    close(pfd[0]);

    /* 短读：先用单次 read 吃掉前 64 字节（旧实现只调一次 read），
     * 再用 read_all 读剩下的 1 MiB - 64，必须读满且逐字节一致。 */
    const char *big = "/tmp/buglab3_shortio_shortread";
    int fd = open(big, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) return 1;
    size_t bw = 0;
    if (write_all(fd, src, n, &bw) != (long)n) return 1;
    close(fd);
    fd = open(big, O_RDONLY);
    char first[64];
    ssize_t one_read = read(fd, first, sizeof first);
    size_t rest = 0;
    long rr = read_all(fd, drain, n - sizeof first, &rest);
    close(fd);
    unlink(big);
    int short_ok = one_read == 64 && rr == (long)(n - 64) && rest == n - 64 &&
                   memcmp(src + 64, drain, n - 64) == 0;
    printf("shortio: short-read rest ret=%ld got=%zu bytes_equal=%s\n", rr, rest,
           short_ok ? "yes" : "NO");
    rc |= !short_ok;

    free(src);
    free(drain);
    return rc;
}
