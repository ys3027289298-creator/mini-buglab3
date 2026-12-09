/*
 * 回归测试：权限位语义（permbits）
 *
 * 旧实现有两个叠加缺陷：
 *   - 0600 写成十进制 1100、0644 写成 644，落盘 mode 变成 02114 / 01204；
 *   - 判定按"只读位"取反，没看写位，于是设了只读照样能写、设了可写反而
 *     写不了，两种都设时才对得上——0..7 里只有 4 个组合行为正确。
 *
 * 现在固定以下回归点（对应题目要求）：
 *   1. 设了只读 -> 写必须被拒绝；
 *   2. 设了可写 -> 写必须成功；
 *   3. 只读 + 可写都设 -> 写成功；
 *   4. 两者都不设 -> 写拒绝；
 *   5. 0..7 每一档都满足前四条，且磁盘 mode 与位一一对应；
 *   6. 越界权限值（>7）一律报错，不静默截断；
 *   7. 权限位改动立刻生效，不重开文件。
 *
 * 失败打印 PERMBITS_TEST result=FAIL 并返回非零。
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "permbits.h"

static int g_fail = 0;

#define REQUIRE(cond, ...)                                                     \
    do {                                                                       \
        if (!(cond)) {                                                         \
            g_fail++;                                                          \
            printf("permbits: FAIL ");                                         \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

int main(void) {
    setbuf(stdout, NULL);
    char dir[] = "/tmp/buglab3_perm_XXXXXX";
    if (!mkdtemp(dir)) {
        printf("permbits: mkdtemp failed\n");
        return 2;
    }

    /* 旧的 make_private/make_public：mode 必须 0600 / 0644 */
    char path[256];
    snprintf(path, sizeof path, "%s/private.txt", dir);
    make_private(path);
    struct stat st;
    stat(path, &st);
    printf("permbits: private mode=%04o (expect 0600)\n",
           (unsigned)(st.st_mode & 07777));
    REQUIRE((st.st_mode & 07777) == 0600, "make_private mode=%04o want 0600",
            (unsigned)(st.st_mode & 07777));

    snprintf(path, sizeof path, "%s/public.txt", dir);
    make_public(path);
    stat(path, &st);
    printf("permbits: public mode=%04o (expect 0644)\n",
           (unsigned)(st.st_mode & 07777));
    REQUIRE((st.st_mode & 07777) == 0644, "make_public mode=%04o want 0644",
            (unsigned)(st.st_mode & 07777));

    /* 四条语义 */
    printf("permbits: readonly(4) writable=%d (expect 0)\n",
           perm_can_write(PERM_READ));
    REQUIRE(perm_can_write(PERM_READ) == 0, "readonly must reject write");
    printf("permbits: writable(2) writable=%d (expect 1)\n",
           perm_can_write(PERM_WRITE));
    REQUIRE(perm_can_write(PERM_WRITE) == 1, "writable must allow write");
    printf("permbits: read+write(6) writable=%d (expect 1)\n",
           perm_can_write(PERM_READ | PERM_WRITE));
    REQUIRE(perm_can_write(PERM_READ | PERM_WRITE) == 1,
            "read+write must allow write");
    printf("permbits: neither(0) writable=%d (expect 0)\n", perm_can_write(0));
    REQUIRE(perm_can_write(0) == 0, "neither must reject write");

    /* 0..7 全档：真实落盘 + 门写入 */
    int bad = 0;
    for (unsigned bits = 0; bits <= 7; bits++) {
        char p[256];
        snprintf(p, sizeof p, "%s/mode%u.bin", dir, bits);
        unlink(p);
        if (perm_create_path(p, bits) != 0) {
            bad++;
            continue;
        }
        unsigned on_disk = 99;
        if (perm_read_path(p, &on_disk) != 0 || on_disk != bits) bad++;

        perm_gate_t g;
        if (perm_gate_init(&g, p, bits) != 0) { bad++; continue; }
        errno = 0;
        long n = perm_gate_write(&g, "Z", 1);
        int want = (bits & PERM_WRITE) != 0;
        if (want ? (n != 1) : (n != -1 || errno != EACCES)) bad++;
        perm_gate_close(&g);
        unlink(p);
    }
    printf("permbits: modes 0..7 real-write bad=%d (expect 0)\n", bad);
    REQUIRE(bad == 0, "modes 0..7 real write mismatches=%d", bad);

    /* 越界报错，不静默截断 */
    char p[256];
    snprintf(p, sizeof p, "%s/bad.bin", dir);
    unlink(p);
    errno = 0;
    REQUIRE(perm_create_path(p, 8) == -1 && errno == EINVAL,
            "bits=8 must be EINVAL");
    REQUIRE(perm_apply_path(p, 16) == -1 && errno == EINVAL,
            "bits=16 must be EINVAL");
    REQUIRE(perm_can_write(8) == 0 && perm_can_write(255) == 0,
            "out of range must never be writable");

    /* 改动立刻生效，不重开文件 */
    snprintf(p, sizeof p, "%s/live.bin", dir);
    unlink(p);
    perm_gate_t g;
    REQUIRE(perm_gate_init(&g, p, PERM_READ | PERM_WRITE) == 0, "gate init");
    int fd = perm_gate_fd(&g);
    REQUIRE(perm_gate_write(&g, "a", 1) == 1, "initial write");
    REQUIRE(perm_gate_set(&g, PERM_READ) == 0, "switch to readonly");
    errno = 0;
    long n = perm_gate_write(&g, "b", 1);
    REQUIRE(n == -1 && errno == EACCES, "write right after readonly must fail");
    REQUIRE(perm_gate_fd(&g) == fd, "fd must not be reopened");
    REQUIRE(perm_gate_set(&g, PERM_READ | PERM_WRITE) == 0, "switch back");
    REQUIRE(perm_gate_write(&g, "c", 1) == 1, "write right after rw must work");
    perm_gate_close(&g);
    unlink(p);

    char cmd[320];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) { /* 尽力清理 */ }

    if (g_fail) {
        printf("PERMBITS_TEST result=FAIL failures=%d\n", g_fail);
        return 1;
    }
    printf("PERMBITS_TEST result=PASS\n");
    return 0;
}
