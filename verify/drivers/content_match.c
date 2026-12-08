/* verify/drivers/content_match.c
 *
 * 验收结果 2（未释放时的内容比对）的探针：对一组长度/形态各异的字符串，
 * 写入容器后、释放之前，把 box_get 读到的内容按原始字节 hex 输出为 JSON。
 * 同一个探针分别链接重做后的 src/dangling.c 与 HEAD 原始
 * verify/ref/dangling.c，由 verify/compare_content.py 逐字节比对两份输出，
 * 要求完全一致——即“重做之后未释放时读到的内容与现在完全一致”。
 *
 * 用法: content_match --out PATH.json [--label LABEL]
 */
#define _GNU_SOURCE
#include "dangling.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXLEN 65536

static void hex_encode(const unsigned char *p, size_t n, char *out) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hx[p[i] >> 4];
        out[2 * i + 1] = hx[p[i] & 0x0f];
    }
    out[2 * n] = '\0';
}

/* 生成第 idx 个用例的输入字符串，返回长度。buf 容量至少 MAXLEN+1。 */
static size_t make_input(unsigned idx, char *buf) {
    switch (idx) {
    case 0: buf[0] = '\0'; return 0;
    case 1: strcpy(buf, "a"); return 1;
    case 2: strcpy(buf, "hello"); return 5;                 /* 仓库原测试串 */
    case 3: strcpy(buf, "STALE-STRING-BEFORE-RELEASE-0123456789-ABCDEF");
            return strlen(buf);
    case 4: strcpy(buf, "hello world, 你好"); /* 多字节 UTF-8，不含 NUL */
            return strlen(buf);
    default: {
        /* 长度阶梯：1,2,3,7,8,15,16,17,31,32,33,63,64,65,127,128,255,
         * 256,1023,1024,4096,65536；确定性循环图案，含可见与高位字节。 */
        static const size_t lens[] = {
            1, 2, 3, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65,
            127, 128, 255, 256, 1023, 1024, 4096, 65536
        };
        unsigned k = idx - 5;
        if (k >= sizeof lens / sizeof lens[0]) k = sizeof lens / sizeof lens[0] - 1;
        size_t n = lens[k];
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)(0x20 + (i * 37u + idx * 13u) % 95);
            if (c == 0x7f) c = '?';
            buf[i] = (char)c;
        }
        buf[n] = '\0';
        return n;
    }
    }
}

int main(int argc, char **argv) {
    const char *outpath = NULL, *label = "unknown";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--out") && i + 1 < argc) outpath = argv[++i];
        else if (!strcmp(argv[i], "--label") && i + 1 < argc) label = argv[++i];
        else { fprintf(stderr, "unknown arg: %s\n", argv[i]); return 2; }
    }
    if (!outpath) { fprintf(stderr, "usage: content_match --out PATH [--label L]\n"); return 2; }

    char *input = malloc(MAXLEN + 1);
    char *hex = malloc(2 * MAXLEN + 1);
    if (!input || !hex) { perror("malloc"); return 2; }

    FILE *f = fopen(outpath, "w");
    if (!f) { perror("out fopen"); return 2; }
    fprintf(f, "{\n  \"tool\": \"content_match\",\n  \"label\": \"%s\",\n"
               "  \"cases\": [\n", label);

    int self_fail = 0;
    enum { NCASES = 27 };
    for (unsigned idx = 0; idx < NCASES; idx++) {
        size_t n = make_input(idx, input);
        strbox_t b;
        box_init(&b);
        if (!box_set(&b, input)) {
            fprintf(stderr, "case %u: box_set failed\n", idx);
            return 2;
        }
        const char *got = box_get(&b); /* 释放之前读：两种实现都应有效 */
        size_t got_len = got ? strlen(got) : (size_t)-1;
        int exact = (got != NULL && got_len == n && memcmp(got, input, n) == 0);
        if (!exact) self_fail = 1;
        hex_encode((const unsigned char *)got, n, hex);
        fprintf(f, "    {\"idx\": %u, \"len\": %zu, \"self_exact\": %s, "
                   "\"content_hex\": \"%s\"}%s\n",
                idx, n, exact ? "true" : "false", hex,
                idx + 1 < NCASES ? "," : "");
        box_free(&b);
    }
    fprintf(f, "  ],\n  \"self_check_pass\": %s\n}\n",
            self_fail ? "false" : "true");
    fclose(f);
    free(input);
    free(hex);

    printf("content_match label=%s cases=%d self_check_pass=%d -> %s\n",
           label, NCASES, !self_fail, outpath);
    return self_fail ? 1 : 0;
}
