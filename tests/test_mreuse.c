#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "mreuse.h"

int main(void) {
    setbuf(stdout, NULL);
    const char *p = "/tmp/buglab3_map";
    int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    for (int i = 0; i < 4096; i++) { char c = (char)(i & 0xff); write(fd, &c, 1); }
    close(fd);

    size_t len = 0;
    void *base = map_file(p, &len);
    printf("mreuse: len=%zu found=%ld\n", len, find_byte(base, len, 0x55));

    /* 先解除映射，再拿旧指针查 */
    unmap_file(base, len);
    printf("mreuse: after unmap base=%p\n", base);
    long again = find_byte(base, len, 0x55);
    printf("mreuse: after unmap found=%ld\n", again);
    return 0;
}
