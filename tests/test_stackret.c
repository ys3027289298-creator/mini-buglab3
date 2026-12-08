#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stackret.h"

/*
 * 原 demo 的调用点改造：缓冲改为调用方提供。
 * 下面 8 个调用点（call site #1..#8）一次改到位，覆盖栈缓冲、
 * 堆缓冲、容量截断、零长、负值、复用同一缓冲、use_buf 拼装等形态。
 */
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            printf("stackret: FAIL %s:%d: %s\n", __FILE__, __LINE__,   \
                   #cond);                                              \
            return 1;                                                   \
        }                                                               \
    } while (0)

int main(void) {
    setbuf(stdout, NULL);

    /* #1 栈缓冲，原 demo 的 n=8 场景 */
    char s1[64];
    size_t r1 = make_buf(s1, sizeof s1, 8);
    CHECK(r1 == 8);
    CHECK(strcmp(s1, "abcdefgh") == 0);
    printf("stackret: #1 stack buf='%s'\n", s1);

    /* 先调别的函数把栈抹一遍，旧指针现在仍必须读得出原内容 */
    char filler[128];
    memset(filler, 'Z', sizeof filler);
    printf("stackret: #1 first byte after clobber=%c\n", s1[0]);
    CHECK(s1[0] == 'a');

    /* #2 堆缓冲，调用方自行配对 malloc/free */
    char *h = (char *)malloc(64);
    CHECK(h != NULL);
    size_t r2 = make_buf(h, 64, 10);
    CHECK(r2 == 10 && strcmp(h, "abcdefghij") == 0);
    printf("stackret: #2 heap buf='%s'\n", h);
    free(h); /* 与上面的 malloc 配对 */

    /* #3 容量截断：cap=5 只能写 4 个内容字节 + '\0' */
    char s3[5];
    size_t r3 = make_buf(s3, sizeof s3, 64);
    CHECK(r3 == 4 && strcmp(s3, "abcd") == 0);
    printf("stackret: #3 truncated buf='%s'\n", s3);

    /* #4 零长填充：只写结尾 '\0' */
    char s4[8] = "xxxxxxxx";
    size_t r4 = make_buf(s4, sizeof s4, 0);
    CHECK(r4 == 0 && s4[0] == '\0');
    printf("stackret: #4 zero-len buf='%s'\n", s4);

    /* #5 负值视同 0，契约保证可复现 */
    char s5[8] = "xxxxxxxx";
    size_t r5 = make_buf(s5, sizeof s5, -3);
    CHECK(r5 == 0 && s5[0] == '\0');
    printf("stackret: #5 negative n buf='%s'\n", s5);

    /* #6 单字节最小容量：只能放下 '\0' */
    char s6[1];
    size_t r6 = make_buf(s6, sizeof s6, 8);
    CHECK(r6 == 0 && s6[0] == '\0');
    printf("stackret: #6 cap=1 first byte=%d\n", (int)s6[0]);

    /* #7 同一缓冲连续复用，第二次完整覆盖第一次 */
    char s7[64];
    make_buf(s7, sizeof s7, 30);
    size_t r7 = make_buf(s7, sizeof s7, 8);
    CHECK(r7 == 8 && strcmp(s7, "abcdefgh") == 0);
    printf("stackret: #7 reused buf='%s'\n", s7);

    /* #8 use_buf 拼装读取，返回后缓冲仍归调用方 */
    int u = use_buf(s7, (int)r7);
    CHECK(u == (int)r7);
    CHECK(strcmp(s7, "abcdefgh") == 0);
    printf("stackret: #8 use=%d buf still='%s'\n", u, s7);

    /* 防御契约：NULL / cap=0 返回 0 且不写内存 */
    CHECK(make_buf(NULL, 8, 8) == 0);
    char dead[4] = "abc";
    CHECK(make_buf(dead, 0, 8) == 0);
    CHECK(dead[0] == 'a');
    CHECK(use_buf(NULL, 8) == 0);

    printf("stackret: PASS (8 call sites, buffer-owned-by-caller)\n");
    return 0;
}
