/* 旧调用方探针：按旧契约编写的老代码，用新头文件编译。
 *
 * 旧契约：int read_many(paths, n, buf, sz)，返回成功计数。
 * 旧调用方把返回值当正整数使用；这里用新接口后，实现必须仍然给出
 * “成功计数”这一语义（新接口把它放在 stats.ok）。探针逐行输出
 * old_ok=<旧返回值> 与 stats_ok=<新计数>，并由脚本断言两者相等。
 *
 * 用 NEW_API 编译时走新签名；否则走旧签名（只用于和旧实现对照）。
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include "fdleak.h"

static void mk(const char *p, const char *c) {
    int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd >= 0) { ssize_t w = write(fd, c, strlen(c)); (void)w; close(fd); }
}

int main(void) {
    setbuf(stdout, NULL);
    mk("/tmp/caller_a", "x=1\n");
    mk("/tmp/caller_b", "y=2\n");
    const char *p[] = {"/tmp/caller_a", "/tmp", "/tmp/caller_b", "/tmp/nope"};
    static char buf[128];

#ifdef NEW_API
    read_many_stats_t st;
    int rc = read_many(p, 4, buf, sizeof buf, &st);
    printf("caller_probe: ok=%d rc=%d\n", st.ok, rc);
#else
    int ok = read_many(p, 4, buf, sizeof buf);
    printf("caller_probe: ok=%d rc=%d\n", ok, ok);
#endif
    return 0;
}
