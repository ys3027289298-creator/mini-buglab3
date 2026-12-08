/* 接口等价探针。旧实现默认编译（旧接口），新实现 -DNEW_API。
 *
 * 等价判据（只对合法输入）：
 *   - read_head：每次的返回码逐一对齐，读到内容的字节逐一对齐。
 *   - read_many：旧接口的返回值（成功计数）与新接口 stats.ok 必须相等。
 * 新接口额外的返回值约定（0/1/-1 与 open_failed/read_failed 拆分）属于本次契约变更，
 * 这一部分打印为 CONTRACT 行，单列记录，不参与等价比较。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include "fdleak.h"

#ifdef NEW_API
#define CALL_MANY(paths, n, buf, sz, stats) read_many(paths, n, buf, sz, &(stats))
typedef read_many_stats_t stats_t;
static int s_ok, s_open, s_read;
static int s_rc;
static void grab(int rc, stats_t *st) {
    s_rc = rc; s_ok = st->ok; s_open = st->open_failed; s_read = st->read_failed;
}
#else
#define CALL_MANY(paths, n, buf, sz, stats) read_many(paths, n, buf, sz)
typedef struct { int ok; int open_failed; int read_failed; } stats_t;
static int s_ok, s_open, s_read;
static int s_rc;
static void grab(int rc, stats_t *st) {
    /* 旧接口：返回值就是成功计数 */
    (void)st; s_rc = rc; s_ok = rc; s_open = -1; s_read = -1;
}
#endif

static void mk(const char *p, const char *c) {
    int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd >= 0) { ssize_t w = write(fd, c, strlen(c)); (void)w; close(fd); }
}

static char buf[128];

static void emit(const char *tag, int rc, stats_t st) {
    grab(rc, &st);
    /* CORE：新旧都能表达的语义 —— 成功计数 */
    printf("CORE %-10s ok=%d\n", tag, s_ok);
#ifdef NEW_API
    /* CONTRACT：新的返回值约定，仅新接口 */
    printf("CONTRACT %-10s rc=%d open_failed=%d read_failed=%d\n",
           tag, s_rc, s_open, s_read);
#endif
}

int main(void) {
    setbuf(stdout, NULL);
    mk("/tmp/equiv_a", "alpha=1\n");
    mk("/tmp/equiv_b", "beta=2\n");
    mk("/tmp/equiv_empty", "");
    stats_t st = {0, 0, 0};

    printf("CORE group=all_ok\n");
    const char *ok_paths[] = {"/tmp/equiv_a", "/tmp/equiv_b", "/tmp/equiv_empty"};
    emit("all_ok", CALL_MANY(ok_paths, 3, buf, sizeof buf, st), st);
    printf("CORE bytes_read_head=%ld,%ld,%ld\n",
           read_head(ok_paths[0], buf, sizeof buf),
           read_head(ok_paths[1], buf, sizeof buf),
           read_head(ok_paths[2], buf, sizeof buf));
    printf("CORE content_a=%s\n", read_head(ok_paths[0], buf, sizeof buf) >= 0 ? buf : "(none)");
    printf("CORE content_b=%s\n", read_head(ok_paths[1], buf, sizeof buf) >= 0 ? buf : "(none)");

    printf("CORE group=open_fail\n");
    const char *bad_paths[] = {"/tmp/equiv_a", "/tmp/does_not_exist_xyz", "/tmp/equiv_b"};
    emit("open_fail", CALL_MANY(bad_paths, 3, buf, sizeof buf, st), st);
    printf("CORE bytes_read_head=%ld,%ld,%ld\n",
           read_head(bad_paths[0], buf, sizeof buf),
           read_head(bad_paths[1], buf, sizeof buf),
           read_head(bad_paths[2], buf, sizeof buf));

    printf("CORE group=read_fail\n");
    const char *rd_paths[] = {"/tmp/equiv_a", "/tmp", "/tmp/equiv_b"};
    emit("read_fail", CALL_MANY(rd_paths, 3, buf, sizeof buf, st), st);
    printf("CORE bytes_read_head=%ld,%ld,%ld\n",
           read_head(rd_paths[0], buf, sizeof buf),
           read_head(rd_paths[1], buf, sizeof buf),
           read_head(rd_paths[2], buf, sizeof buf));

    printf("CORE group=mixed_seq\n");
    const char *mix_paths[] = {"/tmp", "/tmp/equiv_a", "/tmp/does_not_exist_xyz", "/tmp/equiv_empty", "/tmp"};
    emit("n0", CALL_MANY(mix_paths, 5, buf, 0, st), st);
    emit("n1", CALL_MANY(mix_paths, 5, buf, sizeof buf, st), st);
    emit("empty", CALL_MANY(NULL, 0, buf, sizeof buf, st), st);
    return 0;
}
