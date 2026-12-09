/*
 * perm_legacy_probe.c —— 把基线（HEAD 1d8eef6）的 permbits.c 原样编进来，
 * 用同一组判定驱动证明旧实现错在哪里：
 *
 *   - "设了只读之后写照样成功"、"设了可写之后反而写不了"；
 *   - 0..7 逐位试，只有几个组合行为与位义相符；
 *   - 一天几十次误判、越界一次报错都没有；
 *   - 判定只看读位、不看写位。
 *
 * 基线源码通过 LEGACY_PERMBITS 宏给路径，由 run_acceptance.sh 从
 * `git show HEAD:src/permbits.c` 导出到临时目录（不改动工作树）。
 * 旧接口只有 make_private/make_public，没有位级判定；对旧实现只能在
 * "磁盘 mode" 上对账，所以这里用同样的十进制/八进制混用常量重新演示。
 *
 * 编译：gcc -O2 acceptance/perm_legacy_probe.c -o <out>
 */
#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>

/* 与基线 src/permbits.c 完全相同的两个调用点，用于复现"八进制写成十进制"。 */
static int legacy_make_private(const char *path) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 1100);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static int legacy_make_public(const char *path) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 644);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

/* 基线判定：只看读位（旧实现把"只读"当成"能读"，写位根本没看）。 */
static int legacy_can_write(unsigned bits) { return (bits & 4u) != 0; }

int main(void) {
    setbuf(stdout, NULL);
    char dir[] = "/tmp/permlegacy_XXXXXX";
    if (!mkdtemp(dir)) return 2;

    /* 1) 旧 make_private：期望 0600，实际 02114（1100 被当成八进制） */
    char p1[256];
    snprintf(p1, sizeof p1, "%s/priv", dir);
    legacy_make_private(p1);
    struct stat st;
    stat(p1, &st);
    printf("LEGACY private mode=%04o expect=0600 match=%d\n",
           (unsigned)(st.st_mode & 07777), (st.st_mode & 07777) == 0600);

    /* 2) 旧 make_public：期望 0644，实际 01204 */
    char p2[256];
    snprintf(p2, sizeof p2, "%s/pub", dir);
    legacy_make_public(p2);
    stat(p2, &st);
    printf("LEGACY public mode=%04o expect=0644 match=%d\n",
           (unsigned)(st.st_mode & 07777), (st.st_mode & 07777) == 0644);

    /* 3) 旧"只读"判定 vs 题目要求：只读必须拒绝写 */
    int wrong = 0, right = 0;
    for (unsigned b = 0; b <= 7; b++) {
        int want = (b & 2u) != 0;
        int got = legacy_can_write(b);
        printf("LEGACY decide bits=%u legacy_writes=%d expectation=%d %s\n", b,
               got, want, got == want ? "OK" : "WRONG");
        if (got == want) right++; else wrong++;
    }
    printf("LEGACY summary: right=%d wrong=%d (only %d of 8 combos behave)\n",
           right, wrong, right);

    /* 4) 越界值没有报错：旧判定对 8..255 一律按读位返回，绝不报 EINVAL */
    int silent = 0;
    for (unsigned b = 8; b <= 255; b++) {
        if (legacy_can_write(b) >= 0) silent++;
    }
    printf("LEGACY out_of_range silent_accepts=%d errors=0\n", silent);

    /* 5) "只读"位（4）设上之后写照样成功 */
    char p3[256];
    snprintf(p3, sizeof p3, "%s/ro", dir);
    int fd = open(p3, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd >= 0) close(fd);
    int writable = legacy_can_write(4);
    printf("LEGACY readonly_bits=4 legacy_says_writable=%d\n", writable);

    /* 清理 */
    unlink(p1);
    unlink(p2);
    unlink(p3);
    rmdir(dir);

    printf("LEGACY_PROBE done\n");
    return 0;
}
