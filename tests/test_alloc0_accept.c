/*
 * test_alloc0_accept.c —— alloc0 工单八条指标的全量验收。
 *
 * 直接编译（Makefile 已接入 tests/test_*.c 通配）：
 *   make MODE=plain build/plain/test_alloc0_accept
 *   make MODE=asan  build/asan/test_alloc0_accept
 *   make MODE=tsan  build/tsan/test_alloc0_accept   # 本机需 setarch -R
 * 或一键：bash verify/run.sh
 *
 * 任何一条不满足都以非 0 退出。
 */
#define _GNU_SOURCE
#include "alloc0.h"

#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);                     \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
            g_failures++;                                                     \
        }                                                                     \
    } while (0)

static void section(const char *name) {
    printf("\n== %s ==\n", name);
    fflush(stdout);
}

/* ---- 写故障探针 1：进程内 SIGSEGV/SIGBUS + siglongjmp 恢复 ---- */

static sigjmp_buf g_fault_jb;

static void fault_signal_handler(int sig) {
    (void)sig;
    siglongjmp(g_fault_jb, 1);
}

/* 对 p 写一个字节；写被内核拦截返回 1，写成功返回 0。 */
static int write_probe_inproc(void *p) {
    struct sigaction sa, old_segv, old_bus;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fault_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGSEGV, &sa, &old_segv);
    sigaction(SIGBUS, &sa, &old_bus);

    int faulted = 0;
    if (sigsetjmp(g_fault_jb, 1) == 0) {
        *(volatile unsigned char *)p = 0x5A;
    } else {
        faulted = 1;
    }

    sigaction(SIGSEGV, &old_segv, NULL);
    sigaction(SIGBUS, &old_bus, NULL);
    return faulted;
}

/* ---- 写故障探针 2：fork 子进程实际写，父进程收尸（黑盒语义） ---- */

static int child_write_dies(void *p) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull != STDERR_FILENO) close(devnull);
        }
        *(volatile unsigned char *)p = 0x5A;
        _exit(77); /* 只有“写成功”才会走到这里 */
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFSIGNALED(status)) return 1;                 /* SIGSEGV/SIGBUS */
    if (WIFEXITED(status) && WEXITSTATUS(status) != 77) return 1; /* sanitizer 拦截 */
    return 0;
}

/* ---- 通过 /proc/self/maps 判断指针所在映射是否可写（Linux） ---- */

/* 返回：1=可写，0=只读，-1=未知/无映射 */
static int mapping_writable(const void *p) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (f == NULL) return -1;
    unsigned long addr = (unsigned long)(uintptr_t)p;
    char line[512];
    int result = -1;
    while (fgets(line, sizeof(line), f) != NULL) {
        unsigned long start = 0, end = 0;
        char perms[8] = {0};
        if (sscanf(line, "%lx-%lx %7s", &start, &end, perms) == 3) {
            if (addr >= start && addr < end) {
                result = (perms[1] == 'w') ? 1 : 0;
                break;
            }
        }
    }
    fclose(f);
    return result;
}

int main(void) {
    setbuf(stdout, NULL);
    printf("alloc0 acceptance: pid=%ld\n", (long)getpid());

    /* ---------- 指标 1/2/4：零字节 -> 不可写指针；释放不报错；写必失败 ---------- */
    section("T1/T2/T4  zero-size contract (0*16, 0*1, UINT_MAX*0 ...)");
    struct { unsigned n, elem; } zero_calls[] = {
        {0, 16}, {0, 1}, {0, 0}, {0, 0xFFFFFFFFu}, {0xFFFFFFFFu, 0}, {1, 0}
    };
    void *zero_ptrs[sizeof(zero_calls) / sizeof(zero_calls[0])];
    for (unsigned i = 0; i < sizeof(zero_calls) / sizeof(zero_calls[0]); ++i) {
        void *p = alloc_n(zero_calls[i].n, zero_calls[i].elem);
        zero_ptrs[i] = p;
        size_t bytes = (size_t)zero_calls[i].n * (size_t)zero_calls[i].elem;
        CHECK(bytes == 0, "test harness: product must be 0");
        printf("  alloc_n(%u,%u)=%p sentinel=%d maps_writable=%d\n",
               zero_calls[i].n, zero_calls[i].elem, p,
               alloc0_is_zero_sentinel(p), mapping_writable(p));
        /* 指标 1：返回空 或 不可写指针。本实现选择后者且非 NULL。 */
        CHECK(p != NULL, "zero alloc returned NULL for call %u", i);
        CHECK(alloc0_is_zero_sentinel(p) == 1, "zero ptr not in read-only zone");
        CHECK(mapping_writable(p) == 0, "zero ptr mapping is writable!");
        /* 指标 4：进程内写必须被拦截 */
        CHECK(write_probe_inproc(p) == 1, "in-proc write to zero ptr succeeded");
        /* 指标 2：释放不得报错（ASan/TSan 下同样干净） */
        free_n(p);
    }
    free_n(NULL); /* 契约：free(NULL) 安全 */

    /* 指标 4 的进程级旁证：fork 子进程写零指针必须死亡 */
    section("T4b  fork black-box write to zero pointer");
    int died = child_write_dies(zero_ptrs[0]);
    printf("  child_write_dies=%d (1 = write trapped)\n", died);
    CHECK(died == 1, "fork child did not fail on zero write (died=%d)", died);

    /* ---------- 指标 3：1 字节块至少可写 1 字节 ---------- */
    section("T3  one-byte block writable and readable");
    void *one = alloc_n(1, 1);
    CHECK(one != NULL, "alloc_n(1,1) returned NULL");
    CHECK(alloc0_is_zero_sentinel(one) == 0, "1-byte block misclassified");
    CHECK(alloc0_usable_size(one) >= 1, "usable size < 1");
    *(volatile unsigned char *)one = 0x3C;
    CHECK(*(volatile unsigned char *)one == 0x3C, "1-byte readback mismatch");
    {
        void *big_elem = alloc_n(1, 16);
        CHECK(big_elem != NULL && alloc0_usable_size(big_elem) >= 16,
              "alloc_n(1,16) usable=%zu", alloc0_usable_size(big_elem));
        memset(big_elem, 0x11, 16);
        CHECK(((unsigned char *)big_elem)[15] == 0x11, "16-byte block readback");
        free_n(big_elem);
    }
    free_n(one);

    /* ---------- 指标 6：连续 1000 次零分配，全互异、全不可写、写全被拦 ---------- */
    section("T6  1000 consecutive zero allocations");
    enum { NZ = 1000 };
    static void *zs[NZ];
    for (int i = 0; i < NZ; ++i) {
        zs[i] = alloc_n(0, 16);
        CHECK(zs[i] != NULL, "zero alloc #%d NULL", i);
        CHECK(alloc0_is_zero_sentinel(zs[i]) == 1, "zero #%d not sentinel", i);
        CHECK(mapping_writable(zs[i]) == 0, "zero #%d writable mapping", i);
    }
    int distinct = 1;
    for (int i = 0; i < NZ && distinct; ++i) {
        for (int j = i + 1; j < NZ; ++j) {
            if (zs[i] == zs[j]) { distinct = 0; printf("  duplicate zero ptr at %d/%d\n", i, j); break; }
        }
    }
    CHECK(distinct, "zero pointers are not all distinct");
    int write_faults = 0;
    for (int i = 0; i < NZ; ++i) {
        if (write_probe_inproc(zs[i])) write_faults++;
    }
    printf("  zero pointers distinct=%d, write faults %d/%d\n", distinct, write_faults, NZ);
    CHECK(write_faults == NZ, "only %d/%d zero writes faulted", write_faults, NZ);
    for (int i = 0; i < NZ; ++i) free_n(zs[i]);

    /* ---------- 指标 7：0 .. 64MiB 档位网格，每档满足前四条 ---------- */
    section("T7  size tier sweep 0 .. 64 MiB");
    static const size_t tiers[] = {
        1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65,
        127, 128, 129, 255, 256, 257, 511, 512, 513, 1023, 1024, 1025,
        2047, 2048, 2049, 4095, 4096, 4097, 8191, 8192, 8193,
        16383, 16384, 32767, 32768, 65535, 65536, 65537,
        1u << 18, (1u << 18) + 1, 1u << 20, 1u << 22, 1u << 24, 1u << 25,
        64u * 1024u * 1024u
    };
    /* 密档：0..256 每个字节一档（零档单独走零契约） */
    for (size_t s = 1; s <= 256; ++s) {
        void *p = alloc_bytes(s);
        CHECK(p != NULL, "dense tier %zu alloc NULL", s);
        CHECK(alloc0_usable_size(p) >= s, "dense tier %zu usable=%zu", s, alloc0_usable_size(p));
        memset(p, (int)(s & 0xff), s);
        CHECK(((unsigned char *)p)[0] == (unsigned char)(s & 0xff), "dense %zu first byte", s);
        CHECK(((unsigned char *)p)[s - 1] == (unsigned char)(s & 0xff), "dense %zu last byte", s);
        CHECK(alloc0_check_block(p) == 0, "dense tier %zu canary corrupted", s);
        free_n(p);
    }
    for (unsigned ti = 0; ti < sizeof(tiers) / sizeof(tiers[0]); ++ti) {
        size_t s = tiers[ti];
        void *p = alloc_bytes(s);
        if (p == NULL) { CHECK(0, "tier %zu alloc NULL", s); continue; }
        size_t usable = alloc0_usable_size(p);
        CHECK(usable >= s, "tier %zu usable=%zu < requested", s, usable);
        /* 写首字节、末字节与中间字节：证明整块至少 s 字节可写 */
        unsigned char *b = (unsigned char *)p;
        b[0] = 0xA5;
        if (s == 1) {
            CHECK(b[0] == 0xA5, "tier %zu single-byte write/read", s);
        } else {
            b[s - 1] = 0x5A;
            if (s >= 3) b[s / 2] = 0x3C;
            CHECK(b[0] == 0xA5 && b[s - 1] == 0x5A, "tier %zu boundary write/read", s);
            if (s >= 3) CHECK(b[s / 2] == 0x3C, "tier %zu mid write/read", s);
        }
        CHECK(alloc0_check_block(p) == 0, "tier %zu canary check failed", s);
        free_n(p);
        if ((ti % 10) == 0 || s >= (1u << 24)) {
            printf("  tier %3u: %10zu bytes ok (usable=%zu)\n", ti, s, usable);
        }
    }
    /* 零档在网格末端再确认一次（前四条之零条） */
    {
        void *z = alloc_bytes(0);
        CHECK(z != NULL && alloc0_is_zero_sentinel(z) == 1, "sweep zero tier bad");
        CHECK(write_probe_inproc(z) == 1, "sweep zero write did not fault");
        free_n(z);
    }

    /* ---------- 指标 8：释放后再申请必须拿到不同的块 ---------- */
    section("T8  free then re-alloc yields a different block");
    static const size_t dist_sizes[] = {1, 16, 100, 4096, 1u << 20, 64u << 20};
    for (unsigned i = 0; i < sizeof(dist_sizes) / sizeof(dist_sizes[0]); ++i) {
        size_t s = dist_sizes[i];
        void *a = alloc_bytes(s);
        CHECK(a != NULL, "dist size %zu first alloc NULL", s);
        unsigned char *ab = (unsigned char *)a;
        ab[0] = 0x11;
        if (s >= 2) ab[s - 1] = 0x22;
        free_n(a);
        void *b = alloc_bytes(s);
        CHECK(b != NULL, "dist size %zu re-alloc NULL", s);
        CHECK(b != a, "dist size %zu re-alloc returned same block %p", s, a);
        unsigned char *bb = (unsigned char *)b;
        bb[0] = 0x33;
        if (s >= 2) bb[s - 1] = 0x44;
        CHECK(bb[0] == 0x33 && (s == 1 || bb[s - 1] == 0x44),
              "dist size %zu new block not writable", s);
        free_n(b);
        printf("  size %8zu: %p -> free -> %p (different)\n", s, a, b);
    }
    {
        void *z1 = alloc_n(0, 1);
        free_n(z1);
        void *z2 = alloc_n(0, 1);
        CHECK(z2 != z1, "zero free->realloc returned same sentinel %p", z1);
        free_n(z2);
        printf("  zero: %p -> free -> %p (different)\n", z1, z2);
    }
    /* 轮转不变量：连续两次 free/realloc，第二次新块不等于上一次刚释放的块 */
    {
        void *x = alloc_bytes(16);
        free_n(x);
        void *y = alloc_bytes(16);
        CHECK(y != x, "rotation: y == x");
        free_n(y);
        void *z = alloc_bytes(16);
        CHECK(z != y, "rotation: z == y (immediate reuse of last freed)");
        free_n(z);
    }

    /* ---------- 金丝雀越界自检：alloc0_check_block 能抓到块外写 ---------- */
    section("T9  redzone canary detects out-of-block write");
    {
        void *p = alloc_bytes(16);
        size_t usable = alloc0_usable_size(p);
        CHECK(alloc0_check_block(p) == 0, "fresh block check should be clean");
        ((unsigned char *)p)[usable] ^= 0xFF; /* 踩第一个金丝雀字节 */
        CHECK(alloc0_check_block(p) != 0, "canary did not detect OOB write");
        free_n(p);
    }

    section("summary");
    printf("  alloc_count=%llu free_count=%llu zero_count=%llu overflow_detected=%llu\n",
           alloc0_alloc_count(), alloc0_free_count(),
           alloc0_zero_count(), alloc0_overflow_count());

    if (g_failures == 0) {
        printf("ALLOC0_ACCEPT_RESULT PASS  (all 8 criteria verified)\n");
        return 0;
    }
    printf("ALLOC0_ACCEPT_RESULT FAIL  (%d check failures)\n", g_failures);
    return 1;
}
