#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include "shortio.h"

int main(void) {
    setbuf(stdout, NULL);
    int pfd[2];
    if (pipe(pfd) != 0) return 1;
    /* 先把写端设非阻塞，短写就会真的返回部分量 */
    int fl = fcntl(pfd[1], F_GETFL, 0);
    fcntl(pfd[1], F_SETFL, fl | O_NONBLOCK);

    size_t n = 1 << 20;
    char *buf = malloc(n);
    memset(buf, 'x', n);
    long w = write_all(pfd[1], buf, n);
    printf("shortio: wanted=%zu wrote=%ld\n", n, w);

    /* 读端只读一小块，短读 */
    char small[64];
    long r = read_all(pfd[0], small, sizeof small);
    printf("shortio: read wanted=%zu got=%ld\n", sizeof small, r);
    free(buf);
    return 0;
}
