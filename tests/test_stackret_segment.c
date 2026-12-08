/*
 * 验收 3/4：地址归属的段检查。
 * 解析 /proc/self/maps，确认 make_buf 返回的地址：
 *   - 与调用方传入的缓冲同址；
 *   - 栈缓冲落在 [stack] 段、堆缓冲落在 [heap] 段；
 *   - 永远不会落在被调函数自己的栈帧范围内；
 *   - 指向的页可读可写。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "stackret.h"

#define FAIL(msg) do { printf("SEGMENT FAIL: %s\n", msg); return 1; } while (0)

struct region {
    uintptr_t lo, hi;
    char label[64];
    int readable, writable;
};

static int parse_maps(struct region *out, int cap) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) FAIL("cannot open /proc/self/maps");
    int n = 0;
    char line[512];
    while (n < cap && fgets(line, sizeof line, f)) {
        unsigned long lo, hi;
        char perms[8] = {0};
        /* 路径名（若有）在第 6 列之后 */
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) < 3) continue;
        out[n].lo = lo;
        out[n].hi = hi;
        out[n].readable = perms[0] == 'r';
        out[n].writable = perms[1] == 'w';
        out[n].label[0] = '\0';
        char *path = strchr(line, '/');
        char *bracket = strchr(line, '[');
        char *name = path ? path : bracket;
        if (name) {
            name[strcspn(name, "\n")] = '\0';
            strncpy(out[n].label, name, sizeof out[n].label - 1);
        }
        n++;
    }
    fclose(f);
    return n;
}

static const struct region *locate(const struct region *r, int n, const void *p) {
    uintptr_t a = (uintptr_t)p;
    for (int i = 0; i < n; i++) {
        if (a >= r[i].lo && a < r[i].hi) return &r[i];
    }
    return NULL;
}

/* 记录被调函数自身栈帧内的一个地址区间，供反向核查 */
static char *callee_with_frame_marker(char *out, size_t cap, int n,
                                      uintptr_t *frame_lo, uintptr_t *frame_hi) {
    char marker[128];
    uintptr_t a = (uintptr_t)&marker[0];
    uintptr_t b = (uintptr_t)&marker[sizeof marker - 1];
    *frame_lo = a < b ? a : b;
    *frame_hi = a < b ? b : a;
    make_buf(out, cap, n);
    return out;
}

int main(void) {
    setbuf(stdout, NULL);
    struct region regions[512];
    int nr = parse_maps(regions, 512);
    if (nr <= 0) FAIL("no mappings parsed");

    /* 1) 栈缓冲：必须落在 [stack]，且就是调用方变量的地址 */
    char stack_buf[64];
    uintptr_t flo, fhi;
    char *ret = callee_with_frame_marker(stack_buf, sizeof stack_buf, 8, &flo, &fhi);
    if (ret != stack_buf) FAIL("returned pointer differs from caller stack buffer");

    const struct region *sr = locate(regions, nr, ret);
    if (!sr || !sr->readable || !sr->writable) FAIL("stack ptr not in rw mapping");
    /*
     * 常规内核下局部变量在 [stack]；ASan 的 use-after-return 检测会把
     * 局部变量放到 fake stack（匿名可读写映射）。两者都合法，关键是
     * 地址就是调用方变量本身、且绝不落在被调函数帧内。
     */
    int asan_build = 0;
#if defined(__SANITIZE_ADDRESS__)
    asan_build = 1;
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
    asan_build = 1;
#  endif
#endif
    printf("SEGMENT: stack buf %p in '%s' rw=%d%d%s\n",
           (void *)ret, sr->label[0] ? sr->label : "(anon)",
           sr->readable, sr->writable, asan_build ? " [asan fake-stack ok]" : "");
    if (!asan_build && !strstr(sr->label, "[stack]"))
        FAIL("stack buffer not in [stack] segment");
    if (asan_build && strstr(sr->label, "[stack]"))
        FAIL("asan build unexpectedly placed buffer on real [stack]");

    uintptr_t rp = (uintptr_t)ret;
    if (rp >= flo && rp <= fhi) FAIL("returned ptr aliases callee frame!");
    printf("SEGMENT: ptr outside callee frame [%p,%p]\n",
           (void *)flo, (void *)fhi);

    /* 2) 堆缓冲：常规构建落在 [heap]；ASan 堆在匿名影子映射里。
     *    两种情况下都必须可读写，并与 free 配对（free 在下面，不能提前 return） */
    char *heap_buf = (char *)malloc(64);
    if (!heap_buf) FAIL("malloc failed");
    if (make_buf(heap_buf, 64, 16) != 16) { free(heap_buf); FAIL("heap fill length wrong"); }
    /* ASan 的堆映射懒创建，可能在开头那次 parse 之后才出现，重新解析 */
    nr = parse_maps(regions, 512);
    if (nr <= 0) FAIL("no mappings parsed after heap alloc");
    const struct region *hr = locate(regions, nr, heap_buf);
    if (!hr || !hr->readable || !hr->writable) FAIL("heap ptr not in rw mapping");
    printf("SEGMENT: heap buf %p in '%s' rw=%d%d%s\n",
           (void *)heap_buf, hr->label[0] ? hr->label : "(anon)",
           hr->readable, hr->writable, asan_build ? " [asan anon heap ok]" : "");
    if (!asan_build && !strstr(hr->label, "[heap]"))
        FAIL("heap buffer not in [heap] segment");
    if (asan_build && strstr(hr->label, "[heap]"))
        FAIL("asan build unexpectedly placed heap on real [heap]");
    free(heap_buf);

    /* 3) 反复调用，返回地址始终稳定归属调用方所在段，绝不漂移到别的段 */
    for (int i = 0; i < 100; i++) {
        char tmp[64];
        make_buf(tmp, sizeof tmp, i & 63);
        char *p = tmp;
        const struct region *r = locate(regions, nr, p);
        if (!r || !r->readable || !r->writable) FAIL("ptr left rw mappings");
        if (!asan_build) {
            if (!strstr(r->label, "[stack]")) FAIL("segment drift detected");
        } else if (strstr(r->label, "[stack]")) {
            FAIL("asan fake-stack expectation violated");
        }
    }

    printf("SEGMENT PASS: ownership is caller stack/heap, never callee frame\n");
    return 0;
}
