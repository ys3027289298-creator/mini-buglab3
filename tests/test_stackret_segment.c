/*
 * 验收 3/4：地址归属的段检查。
 *
 * 解析 /proc/self/maps，确认 make_buf 返回的地址：
 *   - 落在可读写的堆/匿名映射段，绝不落在 [stack] 段；
 *   - 不与被调函数自身栈帧的任何地址重叠；
 *   - 返回后长期稳定归属同一段，不会漂移。
 *
 * ASan 的堆位于匿名影子映射，同样接受；但任何情况下栈地址都判失败。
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
    if (!f) return -1;
    int n = 0;
    char line[512];
    while (n < cap && fgets(line, sizeof line, f)) {
        unsigned long lo = 0, hi = 0;
        int consumed = 0;
        /* "%lx-%lx"：地址前缀一定匹配；后续列可能被内核按页对齐
         * 合并，仍只需前两列与权限。 */
        if (sscanf(line, "%lx-%lx %n", &lo, &hi, &consumed) < 2) continue;
        char *perms = line + consumed;
        if (perms[0] != 'r' && perms[0] != '-') continue;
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

/* 把地址 p 当刻在 /proc/self/maps 中的归属查出来；找不到返回 0。
 * 每次查询都现读 maps：ASan 的分配区会随新 size class 懒创建而迁移，
 * 缓存下来的旧快照可能还没有覆盖返回地址。 */
static int region_of(const void *p, struct region *out) {
    struct region regions[512];
    int n = parse_maps(regions, 512);
    if (n <= 0) return 0;
    uintptr_t a = (uintptr_t)p;
    for (int i = 0; i < n; i++) {
        if (a >= regions[i].lo && a < regions[i].hi) {
            *out = regions[i];
            return 1;
        }
    }
    return 0;
}

static int is_stack_label(const struct region *r) {
    return strstr(r->label, "[stack]") != NULL;
}

/* 记录被调函数自身栈帧内的一个地址区间，供反向核查 */
static __attribute__((noinline))
char *callee_with_frame_marker(int n, uintptr_t *frame_lo, uintptr_t *frame_hi) {
    char marker[128];
    uintptr_t a = (uintptr_t)&marker[0];
    uintptr_t b = (uintptr_t)&marker[sizeof marker - 1];
    *frame_lo = a < b ? a : b;
    *frame_hi = a < b ? b : a;
    return make_buf(n);
}

/*
 * 从 main 返回非 0：释放已持有的缓冲后立即退出。
 * 注意这里不能写成宏里嵌 FAIL 宏——FAIL 内含 return，嵌进来只会跳出
 * 内层 do-while，不会从 main 返回。
 */
static int fail_and_drop(char *held, const char *msg) {
    drop_buf(held);
    printf("SEGMENT FAIL: %s\n", msg);
    return 1;
}

int main(void) {
    setbuf(stdout, NULL);

    uintptr_t flo, fhi;
    char *p8 = callee_with_frame_marker(8, &flo, &fhi);
    if (!p8) FAIL("make_buf returned NULL");

    struct region r;
    if (!region_of(p8, &r) || !r.readable || !r.writable)
        return fail_and_drop(p8, "returned ptr not in rw mapping");
    printf("SEGMENT: make_buf(8) -> %p in '%s' rw=%d%d\n",
           (void *)p8, r.label[0] ? r.label : "(anon)", r.readable, r.writable);

    /* 1) 绝不能落在 [stack] 段 */
    if (is_stack_label(&r))
        return fail_and_drop(p8, "returned buffer lives on the stack segment!");

    /* 2) 绝不能与被调函数栈帧重叠 */
    uintptr_t rp = (uintptr_t)p8;
    if (rp >= flo && rp <= fhi)
        return fail_and_drop(p8, "returned ptr aliases callee frame!");
    printf("SEGMENT: ptr %p outside callee frame [%p,%p]\n",
           (void *)rp, (void *)flo, (void *)fhi);

    /* 3) 缓冲实际跨页时每一页都必须可读，且不在栈上 */
    int n_probe = 4096;
    char *big = make_buf(n_probe);
    if (!big) return fail_and_drop(p8, "make_buf(4096) returned NULL");
    for (uintptr_t a = (uintptr_t)big; a <= (uintptr_t)big + (uintptr_t)n_probe;
         a += 4096) {
        if (!region_of((void *)a, &r) || !r.readable) {
            drop_buf(big);
            return fail_and_drop(p8, "some page of the buffer is not readable");
        }
        if (is_stack_label(&r)) {
            drop_buf(big);
            return fail_and_drop(p8, "buffer page falls on stack");
        }
    }
    drop_buf(big);

    /* 4) 反复调用，返回地址始终稳定归属可读写段，绝不漂移到栈。
     *    每次现查 maps：ASan 的分配区随新 size class 懒创建而迁移，
     *    旧快照可能还没覆盖新地址。 */
    for (int i = 0; i < 1000; i++) {
        char *p = make_buf(i % 4097);
        if (!p) return fail_and_drop(p8, "make_buf returned NULL in loop");
        if (!region_of(p, &r) || !r.readable || !r.writable) {
            drop_buf(p);
            return fail_and_drop(p8, "ptr left rw mappings");
        }
        if (is_stack_label(&r)) {
            drop_buf(p);
            return fail_and_drop(p8, "segment drift onto stack");
        }
        drop_buf(p);
    }

    drop_buf(p8);
    printf("SEGMENT PASS: heap-owned, never callee frame or stack segment\n");
    return 0;
}
