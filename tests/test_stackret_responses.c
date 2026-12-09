/*
 * 服务端响应路径的生产者：用 make_buf / use_buf 拼出各长度档位的响应行，
 * 供验收服务端落库、前端按接口取回。
 *
 * 每档输出一行机器可读文本：
 *   RESPONSE n=<字节数> len=<use_buf 返回值> fnv64=<内容指纹>
 *            head=<前 8 字节> tail=<后 8 字节> full=<n<=512 时的完整内容>
 *
 * 内容契约：'a'..'z' 循环，末尾 '\0'。
 * 任何一项不符返回非 0。
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "stackret.h"

#define FAIL(msg) do { printf("RESPONSES FAIL: %s\n", msg); return 1; } while (0)

static uint64_t fnv1a64(const char *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)(unsigned char)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static int produce(int n) {
    char *buf = make_buf(n);
    if (!buf) FAIL("make_buf returned NULL");
    for (int i = 0; i < n; i++) {
        if (buf[i] != (char)('a' + i % 26)) FAIL("content pattern mismatch");
    }
    if (buf[n] != '\0') FAIL("terminator missing");

    int used = use_buf(buf, n);
    if (used != n) FAIL("use_buf length mismatch");

    printf("RESPONSE n=%d len=%d fnv64=%016llx head=%.8s",
           n, used, (unsigned long long)fnv1a64(buf, (size_t)n), buf);

    /* 后 8 字节（n < 8 时按可用长度） */
    printf(" tail=");
    int t0 = n > 8 ? n - 8 : 0;
    for (int i = t0; i < n; i++) putchar(buf[i]);

    if (n <= 512) {
        printf(" full=%s", buf);
    }
    putchar('\n');

    drop_buf(buf);
    return 0;
}

int main(void) {
    setbuf(stdout, NULL);
    static const int sizes[] = { 16, 64, 256, 1024, 4096 };
    int nsizes = (int)(sizeof sizes / sizeof sizes[0]);
    for (int k = 0; k < nsizes; k++) {
        if (produce(sizes[k]) != 0) return 1;
    }
    printf("RESPONSES PASS: 5 size tiers assembled and released\n");
    return 0;
}
