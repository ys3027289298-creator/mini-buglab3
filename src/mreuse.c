#include "mreuse.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

void *map_file(const char *path, size_t *len_out) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return 0; }
    void *p = mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return 0;
    *len_out = (size_t)st.st_size;
    return p;
}

void unmap_file(void *p, size_t len) {
    if (p) munmap(p, len);
}

long find_byte(void *base, size_t len, unsigned char want) {
    unsigned char *b = base;
    for (size_t i = 0; i < len; i++) if (b[i] == want) return (long)i;
    return -1;
}
