#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stackret.h"

/*
 * 八 个调用点形态的功能回归：栈/堆无关的调用方用法、容量边界、
 * 零长、负值、缓冲复用、use_buf 拼装、以及显式释放配对。
 */
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            printf("stackret: FAIL %s:%d: %s\n", __FILE__, __LINE__,   \
                   #cond);                                              \
            return 1;                                                   \
        }                                                               \
    } while (0)

/* 把栈整体刷一遍，模拟原缺陷里覆盖旧栈帧的后续调用 */
static __attribute__((noinline)) void clobber_stack(int depth) {
    char frame[256];
    memset(frame, 'Z', sizeof frame);
    if (depth > 0) clobber_stack(depth - 1);
    if (frame[0] == '\x01') printf("%c", frame[0]);
}

int main(void) {
    setbuf(stdout, NULL);

    /* #1 原 demo 的 n=8 场景：返回的地址在函数返回后可读且内容一致 */
    char *p1 = make_buf(8);
    CHECK(p1 != NULL);
    clobber_stack(8); /* 先把栈抹一遍，旧实现这里读到的已是别人的内容 */
    CHECK(p1[0] == 'a' && p1[7] == 'h');
    CHECK(strcmp(p1, "abcdefgh") == 0);
    printf("stackret: #1 buf='%s'\n", p1);
    drop_buf(p1); /* 分配与释放配对 */

    /* #2 十六字节边界：旧实现 ≤16 常看似正确，>16 开始出错，这里两侧都验 */
    char *p2a = make_buf(16);
    char *p2b = make_buf(17);
    CHECK(p2a && p2b);
    CHECK(p2a[0] == 'a' && p2a[15] == 'p' && p2a[16] == '\0');
    CHECK(p2b[0] == 'a' && p2b[15] == 'p' && p2b[16] == 'q' && p2b[17] == '\0');
    printf("stackret: #2 len16 tail='%c' len17 last='%c'\n", p2a[15], p2b[16]);
    drop_buf(p2a);
    drop_buf(p2b);

    /* #3 长缓冲：超出一页，内容逐字节按 a..z 循环 */
    char *p3 = make_buf(4096);
    CHECK(p3 != NULL);
    for (int i = 0; i < 4096; i++) CHECK(p3[i] == (char)('a' + i % 26));
    CHECK(p3[4096] == '\0');
    printf("stackret: #3 len=4096 ok\n");
    drop_buf(p3);

    /* #4 零长：返回的仍是可读、可释放的 1 字节缓冲 */
    char *p4 = make_buf(0);
    CHECK(p4 != NULL);
    CHECK(p4[0] == '\0');
    drop_buf(p4);
    printf("stackret: #4 zero-len buf='%s'\n", "");

    /* #5 负值视同 0，契约保证可复现 */
    char *p5 = make_buf(-3);
    CHECK(p5 != NULL);
    CHECK(p5[0] == '\0');
    drop_buf(p5);
    printf("stackret: #5 negative n treated as 0\n");

    /* #6 连续两次返回不同地址，互不干扰，分别释放 */
    char *a = make_buf(30);
    char *b = make_buf(8);
    CHECK(a && b && a != b);
    CHECK(strcmp(a, "abcdefghijklmnopqrstuvwxyzabcd") == 0);
    CHECK(strcmp(b, "abcdefgh") == 0);
    printf("stackret: #6 two live buffers independent\n");
    drop_buf(a);
    drop_buf(b);

    /* #7 use_buf 拼装读取，返回后缓冲仍归调用方、内容不变 */
    char *p7 = make_buf(8);
    CHECK(p7 != NULL);
    int u = use_buf(p7, 8);
    CHECK(u == 8);
    CHECK(strcmp(p7, "abcdefgh") == 0);
    drop_buf(p7);
    printf("stackret: #7 use=%d\n", u);

    /* #8 防御契约：NULL 与空缓冲 */
    CHECK(use_buf(NULL, 8) == 0);
    int u0 = use_buf("", 8);
    CHECK(u0 == 0);
    drop_buf(NULL); /* 空释放是允许的空操作 */
    printf("stackret: #8 null/empty guards ok\n");

    printf("stackret: PASS (8 call sites, heap-owned, paired release)\n");
    return 0;
}
