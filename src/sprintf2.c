#include "sprintf2.h"

#include <stdio.h>

/*
 * 容量受限的单遍输出汇集器。
 * cap 是调用方缓冲的总字节数（含结尾 NUL）；
 * 任何写入都不得越过 buf[cap - 1]。
 */
typedef struct {
    char *buf;
    size_t cap;
    size_t len;        /* 已写入的内容字节数（不含结尾 NUL） */
    int truncated;     /* 完整行有内容因容量不足被丢弃 */
} row_writer_t;

static void rw_putc(row_writer_t *w, char c) {
    /* 永远保留 1 个字节给结尾 '\0'；容量一到就停止写入。 */
    if (w->len + 1 >= w->cap) {
        w->truncated = 1;
        return;
    }
    w->buf[w->len++] = c;
}

static void rw_puts(row_writer_t *w, const char *s) {
    /* 与旧实现 sprintf(..., "%s", NULL) 在 glibc 下的输出保持一致。 */
    if (s == NULL) {
        s = "(null)";
    }
    while (*s != '\0') {
        rw_putc(w, *s++);
    }
}

/* 等价于 %d：覆盖 INT_MIN，且不依赖有符号取负的未定义行为。 */
static void rw_put_int(row_writer_t *w, int v) {
    char tmp[16];
    unsigned u;
    int n = 0;

    if (v < 0) {
        rw_putc(w, '-');
        /* 先提升到 long long 再取负，得到真正的绝对值；
           直接 (unsigned)v 会拿到二进制位模式（如 -1 -> 4294967295），
           而直接 -v 在 INT_MIN 上是有符号溢出 UB。 */
        u = (unsigned)(-(long long)v);
    } else {
        u = (unsigned)v;
    }
    do {
        tmp[n++] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    } while (u != 0);
    while (n > 0) {
        rw_putc(w, tmp[--n]);
    }
}

/*
 * 渲染 %.3f 字段。
 * 浮点的舍入/特殊值处理继续交给 libc 的 snprintf —— 与旧代码使用
 * 的是同一个转换器，因此短记录的浮点字段逐字节不变。目标是固定大小
 * 的内部暂存（任何 double 的 %.3f 最长约 315 字节），绝不指向调用方
 * 缓冲；之后每个字节仍要经过容量受限的 rw_putc。
 */
static void rw_put_score(row_writer_t *w, double score) {
    char scratch[320];
    int n = snprintf(scratch, sizeof scratch, "%.3f", score);
    if (n < 0) {
        rw_puts(w, "?");
        return;
    }
    if ((size_t)n >= sizeof scratch) {
        n = (int)sizeof scratch - 1; /* 理论上不可达：仅作防御 */
    }
    for (int i = 0; i < n; ++i) {
        rw_putc(w, scratch[i]);
    }
}

int row_format_ex(const row_t *r, char *out, size_t cap, int *truncated) {
    if (truncated != NULL) {
        *truncated = 0;
    }
    if (r == NULL) {
        return -1;
    }
    if (cap == 0) {
        return 0; /* 没有可写位置：不动 out，也无法放 NUL */
    }
    if (out == NULL) {
        return -1;
    }

    row_writer_t w;
    w.buf = out;
    w.cap = cap;
    w.len = 0;
    w.truncated = 0;

    /* 单遍组装：id , name , score —— 与旧格式串完全相同。 */
    rw_put_int(&w, r->id);
    rw_putc(&w, ',');
    rw_puts(&w, r->name);
    rw_putc(&w, ',');
    rw_put_score(&w, r->score);

    out[w.len] = '\0'; /* w.len < cap 恒成立 */
    if (truncated != NULL) {
        *truncated = w.truncated;
    }
    return (int)w.len; /* 实际写入的内容字节数，而非期望长度 */
}

int row_format(const row_t *r, char *out, size_t cap) {
    return row_format_ex(r, out, cap, NULL);
}
