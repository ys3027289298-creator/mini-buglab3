#include "mreuse.h"
#include "fdlife.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

void *map_file(const char *path, size_t *len_out) {
    fdh_t h = fdlife_open_ro(path, "mmap");
    if (h == FDH_INVALID) return 0;
    struct stat st;
    if (fstat(fdlife_raw(h), &st) != 0) {
        fdlife_close(h);
        return 0;
    }
    void *p = mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE,
                   fdlife_raw(h), 0);
    /* 映射失败也要关闭，成功与否都走同一个入口 */
    fdlife_close(h);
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
