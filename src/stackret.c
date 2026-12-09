#include "stackret.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * 重做：缓冲从堆上分配，所有权移交给调用方，由 drop_buf 释放。
 * 任何返回路径上都不存在指向本函数栈帧的指针；返回的内存只有调用方
 * 调用 drop_buf 之后才失效。
 *
 * 性能：26 个字母是编译期常量模式，按 26 字节一块用 memcpy 拼装，
 * 不依赖编译器循环展开，-O0 与 -O2 下单次拼装的耗时形态一致。
 * 短块走 memcpy 内联，长块仍是线性写，不引入额外分配。
 */

static const char stackret_alpha[26] = {
    'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm',
    'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z'
};

char *make_buf(int n) {
    if (n < 0) {
        n = 0;
    }
    size_t len = (size_t)n;
    /* +1 给结尾符；溢出防护：len 来自 int，最大 2^31-1，加 1 不会回绕。 */
    char *buf = (char *)malloc(len + 1);
    if (!buf) {
        return NULL;
    }

    size_t done = 0;
    while (len - done >= sizeof stackret_alpha) {
        memcpy(buf + done, stackret_alpha, sizeof stackret_alpha);
        done += sizeof stackret_alpha;
    }
    if (len > done) {
        memcpy(buf + done, stackret_alpha, len - done);
    }
    buf[len] = '\0';
    return buf;
}

void drop_buf(char *b) {
    /* free(NULL) 无副作用；非 NULL 时与 make_buf 的成功分配一一配对 */
    free(b);
}

int use_buf(const char *b, int n) {
    if (!b) return 0;
    return snprintf(NULL, 0, "%s", b) ? n : 0;
}
