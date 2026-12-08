#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "mreuse.h"

static void write_file(const char *p, unsigned char marker) {
    int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    ftruncate(fd, 4 * 1024 * 1024);   /* 4MB 稀疏文件，只写第一页 */
    unsigned char buf[4096];
    memset(buf, 0, sizeof buf);
    buf[16] = marker;
    ssize_t w = write(fd, buf, sizeof buf);
    (void)w;
    close(fd);
}

int main(void) {
    setbuf(stdout, NULL);
    const char *p = "/tmp/buglab3_map";
    write_file(p, 0x55);
    assert(map_reload(p) == 0);

    map_lease ls;
    assert(map_take(&ls));
    printf("mreuse: gen=%llu len=%zu found=%ld\n",
           (unsigned long long)ls.gen, ls.len, find_byte(&ls, 0x55));
    map_release(&ls);

    /* 旧缺陷场景：卸载之后还拿旧指针查。
     * 现在旧代由在途租约撑着，读到的是正确的旧内容，不会段错误。 */
    map_lease stale;
    assert(map_take(&stale));
    const char *p2 = "/tmp/buglab3_map2";
    write_file(p2, 0x66);
    assert(map_reload(p2) == 0);          /* 旧代关闭入口，但 stale 还活着 */
    long again = find_byte(&stale, 0x55);
    printf("mreuse: stale lease gen=%llu found=%ld (safe, still old file)\n",
           (unsigned long long)stale.gen, again);
    assert(again == 16);
    map_release(&stale);                   /* 归零，旧映射此刻才真正解除 */

    map_lease cur;
    assert(map_take(&cur));
    printf("mreuse: current gen=%llu found=%ld\n",
           (unsigned long long)cur.gen, find_byte(&cur, 0x66));
    map_release(&cur);

    map_shutdown();
    map_lease late;
    assert(!map_take(&late));              /* 卸载后取用被拒绝，不再有裸指针 */
    printf("mreuse: take after shutdown rejected, outstanding=%ld munmaps=%llu\n",
           map_outstanding(), (unsigned long long)map_munmap_calls());
    assert(map_outstanding() == 0);
    return 0;
}
