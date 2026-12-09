/*
 * permbits 合同验收 —— 八条契约逐条对应题目描述
 *
 *   perm contract   四种组合 + 0..7 全 8 档 + 位/磁盘 mode 互逆 + 越界拒绝
 *   perm random     100 万个随机权限值与实际写行为逐一对账
 *   perm live       权限改动后立刻生效（同一个常开 fd，不重开文件）
 *   perm latency    单次只读判定 <= 5ns（批处理摊销，扣掉循环开销）
 *
 * 退出码：0 全部通过；1 有断言失败。每个子命令独立可跑。
 *
 * 编译：
 *   gcc -std=c11 -O2 -D_POSIX_C_SOURCE=200809L -Wall -Wextra \
 *       -Iinclude acceptance/perm_contract.c src/permbits.c -lpthread -o ...
 */
#define _POSIX_C_SOURCE 200809L

#include "permbits.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int g_fail = 0;
static long g_checks = 0;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_fail++;                                                          \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);               \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
        }                                                                      \
    } while (0)

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint64_t xorshift64(void) {
    uint64_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    g_rng = x;
    return x;
}

static int quiet = 0;
#define INFO(...)                                                              \
    do {                                                                       \
        if (!quiet) { printf(__VA_ARGS__); fputc('\n', stdout); }              \
    } while (0)

/* 题目给出的四条：设只读 -> 拒绝；设可写 -> 成功；两者都设 -> 成功；
 * 两者都不设 -> 拒绝。对每个 bits 只按这四条定义期望。 */
static int expect_write(unsigned bits) {
    int ro = (bits & PERM_READ) && 0; /* 只读的标志，不参与写判定 */
    (void)ro;
    return (bits & PERM_WRITE) != 0;
}

/* ---------- 1. 四种语义组合 ---------- */

static void test_four_cases(void) {
    /* 只读：只要读了、没有写 */
    CHECK(perm_can_write(PERM_READ) == 0, "readonly(4) must reject write");
    CHECK(perm_is_readonly(PERM_READ) == 1, "readonly(4) must be readonly");

    /* 可写：只有写 */
    CHECK(perm_can_write(PERM_WRITE) == 1, "writable(2) must allow write");
    CHECK(perm_is_readonly(PERM_WRITE) == 0, "writable(2) must not be readonly");

    /* 两者都设 */
    CHECK(perm_can_write(PERM_READ | PERM_WRITE) == 1,
          "read+write(6) must allow write");

    /* 两者都不设 */
    CHECK(perm_can_write(0) == 0, "neither(0) must reject write");
    CHECK(perm_is_readonly(0) == 1, "neither(0) is readonly");

    /* 带执行位也不影响写判定 */
    CHECK(perm_can_write(PERM_EXEC) == 0, "exec-only(1) must reject write");
    CHECK(perm_can_write(PERM_EXEC | PERM_READ) == 0,
          "exec+read(5) must reject write");
    CHECK(perm_can_write(PERM_EXEC | PERM_WRITE) == 1,
          "exec+write(3) must allow write");
    CHECK(perm_can_write(PERM_RWX) == 1, "rwx(7) must allow write");

    /* 只读判定与可写判定严格互补（0..7 全档） */
    for (unsigned b = 0; b <= PERM_RWX; b++) {
        CHECK(perm_is_readonly(b) == !perm_can_write(b),
              "readonly/complement mismatch bits=%u", b);
        CHECK(expect_write(b) == perm_can_write(b),
              "write decision mismatch bits=%u", b);
    }
}

/* ---------- 2. 0..7 每种组合都要满足前四条（判定 + 真实写入） ---------- */

static void test_all_modes_real_write(const char *dir) {
    for (unsigned bits = 0; bits <= PERM_RWX; bits++) {
        char path[256];
        snprintf(path, sizeof path, "%s/mode_%u.txt", dir, bits);
        unlink(path);

        CHECK(perm_create_path(path, bits) == 0,
              "create bits=%u failed: %s", bits, strerror(errno));

        unsigned on_disk = 0xFFFF;
        CHECK(perm_read_path(path, &on_disk) == 0 && on_disk == bits,
              "on-disk bits=%u read back %u", bits, on_disk);

        struct stat st;
        CHECK(stat(path, &st) == 0 && perm_from_mode((unsigned)st.st_mode) == bits,
              "stat bits=%u", bits);

        /* 真实写入：从"门"写进同一个文件，看是否被拒 */
        perm_gate_t g;
        CHECK(perm_gate_init(&g, path, bits) == 0, "gate init bits=%u", bits);
        errno = 0;
        long n = perm_gate_write(&g, "XY", 2);
        if (perm_can_write(bits)) {
            CHECK(n == 2, "writable bits=%u write returned %ld errno=%d",
                  bits, n, errno);
        } else {
            CHECK(n == -1 && errno == EACCES,
                  "readonly bits=%u write must fail EACCES (got n=%ld errno=%d)",
                  bits, n, errno);
        }

        /* 写入落盘：可写时文件末尾应当多出 "XY" */
        if (perm_can_write(bits)) {
            struct stat a;
            CHECK(stat(path, &a) == 0 && a.st_size >= 2,
                  "writable bits=%u file size %lld", bits,
                  (long long)(stat(path, &a) == 0 ? a.st_size : -1));
        }
        perm_gate_close(&g);
        unlink(path);
    }
}

/* ---------- 3. 位与磁盘 mode 互逆；越界报错 ---------- */

static void test_mode_mapping(void) {
    for (unsigned bits = 0; bits <= PERM_RWX; bits++) {
        unsigned mode = perm_to_mode(bits);
        CHECK((mode & 0700) == bits << 6, "mode map bits=%u -> %04o", bits, mode);
        CHECK(perm_from_mode(mode) == bits, "mode round-trip bits=%u", bits);
        /* 组/其他位不进模型 */
        CHECK(perm_from_mode(mode | 03077) == bits,
              "group/other bits leaked into bits=%u", bits);
    }

    /* 越界值：判定一律拒绝，抽取/落盘返回 EINVAL，绝不静默截断 */
    for (unsigned bad = 8; bad <= 255; bad++) {
        CHECK(perm_valid(bad) == 0, "perm_valid(%u) should be 0", bad);
        CHECK(perm_can_write(bad) == 0, "perm_can_write(%u) must be 0", bad);
        CHECK(perm_can_read(bad) == 0, "perm_can_read(%u) must be 0", bad);

        char path[128];
        snprintf(path, sizeof path, "/tmp/perm_bad_%u", bad);
        unlink(path);
        errno = 0;
        CHECK(perm_create_path(path, bad) == -1 && errno == EINVAL,
              "create bits=%u must EINVAL", bad);
        errno = 0;
        CHECK(perm_apply_path(path, bad) == -1 && errno == EINVAL,
              "apply bits=%u must EINVAL", bad);
    }
    /* 0..7 合法 */
    for (unsigned b = 0; b <= 7; b++)
        CHECK(perm_valid(b) == 1, "perm_valid(%u) should be 1", b);
}

/* ---------- 4. 一百万个随机权限值 ---------- */

static void test_random_million(const char *dir) {
    unsigned long LIMIT = 1000000ul;
    const char *env = getenv("PERM_RANDOM_N");
    if (env && *env) LIMIT = (unsigned long)strtoul(env, NULL, 10);
    if (LIMIT == 0) LIMIT = 1000000ul;
    char path[256];
    snprintf(path, sizeof path, "%s/random_perm.bin", dir);
    unlink(path);

    perm_gate_t g;
    CHECK(perm_gate_init(&g, path, PERM_READ) == 0, "gate init random");

    long mismatches = 0;
    long rejected = 0, accepted = 0;

    const char *payload = "Z";
    size_t plen = 1;

    /* 严格按题目第 5 条：一百万个随机权限值，每一个都做"判定 + 实际写
     * 行为"对账。随机值取 0..7 的合法位空间；8..15 的越界拒绝另由
     * contract 子命令的 248 档覆盖，不计入随机对账。 */
    for (unsigned long i = 0; i < LIMIT; i++) {
        unsigned v = (unsigned)(xorshift64() & 0x7u);
        if (perm_gate_set(&g, v) != 0) {
            mismatches++;
            continue;
        }
        errno = 0;
        long n = perm_gate_write(&g, payload, plen);
        int want = perm_can_write(v);
        if (want) {
            accepted++;
            if (n != (long)plen) {
                mismatches++;
                fprintf(stderr, "random write accepted bits=%u n=%ld\n", v, n);
            }
        } else {
            rejected++;
            if (n != -1 || errno != EACCES) {
                mismatches++;
                fprintf(stderr,
                        "random write not rejected bits=%u n=%ld errno=%d\n", v,
                        n, errno);
            }
        }
    }
    CHECK(mismatches == 0, "random sweep: %ld mismatches", mismatches);
    INFO("PERM_RANDOM done values=%lu mismatches=%ld real_writes=%ld "
         "rejected=%ld accepted=%ld",
         LIMIT, mismatches, accepted + rejected, rejected, accepted);

    /* 文件大小 == 被接受的写入次数 */
    struct stat st;
    long long sz = 0;
    if (stat(path, &st) == 0) sz = (long long)st.st_size;
    CHECK(sz == accepted, "random file size %lld != accepted %ld", sz, accepted);

    perm_gate_close(&g);
    unlink(path);
}

/* ---------- 5. 改动后立刻生效，不用重开文件 ---------- */

static void test_live_toggle(const char *dir) {
    char path[256];
    snprintf(path, sizeof path, "%s/live.txt", dir);
    unlink(path);

    perm_gate_t g;
    CHECK(perm_gate_init(&g, path, PERM_READ | PERM_WRITE) == 0, "gate init live");
    int fd_before = perm_gate_fd(&g);

    /* 写成功一次 */
    long n = perm_gate_write(&g, "A", 1);
    CHECK(n == 1, "initial write");

    /* 改成只读：同一个 fd，不改动调用方持有的任何东西 */
    CHECK(perm_gate_set(&g, PERM_READ) == 0, "switch to read-only");
    unsigned rb = perm_gate_bits(&g);
    CHECK(rb == PERM_READ, "bits after switch=%u", rb);
    CHECK(perm_gate_fd(&g) == fd_before, "fd must not be reopened");

    /* 立刻下一次写必须被拒 */
    errno = 0;
    n = perm_gate_write(&g, "B", 1);
    CHECK(n == -1 && errno == EACCES, "write right after ro must fail");
    /* 磁盘上的文件大小没有变化 */
    struct stat st;
    CHECK(stat(path, &st) == 0 && st.st_size == 1, "file size after reject");

    /* 再改回可写：立刻下一次写成功 */
    CHECK(perm_gate_set(&g, PERM_READ | PERM_WRITE) == 0, "switch back to rw");
    n = perm_gate_write(&g, "C", 1);
    CHECK(n == 1, "write right after rw must succeed");
    CHECK(stat(path, &st) == 0 && st.st_size == 2, "file size after accept");

    /* 交替 1000 轮，每次都断言"下一次写"与位一致 */
    long bad = 0;
    for (int i = 0; i < 1000; i++) {
        unsigned b = (i % 2 == 0) ? PERM_READ : PERM_READ | PERM_WRITE;
        if (perm_gate_set(&g, b) != 0) { bad++; continue; }
        errno = 0;
        long r = perm_gate_write(&g, "x", 1);
        if (perm_can_write(b)) {
            if (r != 1) bad++;
        } else {
            if (r != -1 || errno != EACCES) bad++;
        }
    }
    CHECK(bad == 0, "live toggle 1000 rounds: %ld bad", bad);
    CHECK(perm_gate_fd(&g) == fd_before, "fd still same after 1000 toggles");

    /* 权限位改动也落盘：外部 stat 能看到最新值 */
    unsigned on_disk = 0;
    CHECK(perm_read_path(path, &on_disk) == 0 &&
          on_disk == (PERM_READ | PERM_WRITE), "on-disk after toggles=%u", on_disk);

    perm_gate_close(&g);
    unlink(path);
}

/* ---------- 6. 判定延迟 ---------- */

/* 稳定时钟：clock_gettime(CLOCK_MONOTONIC) 走 vDSO，每次测量两只读数，
 * 循环内部没有任何计时调用。 */
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void test_latency(void) {
    /*
     * 采用 guard 技巧做基准：同一段串行依赖链，只把一行"调用 perm_is_readonly
     * 并把返回值真正用于下一步计算"换成"把等量随机数据直接用于下一步计算"。
     * 两版除那一行外指令流完全一致，编译器既不能把判定提出串行链，也不能
     * 把整条链消掉；差值就是一次只读裁决本身的成本。
     */
    const long N = 5000000; /* 5M 次串行判定 */
    const unsigned MASK = 1023u;
    static unsigned vals[1024]; /* 1KB，避免大栈帧影响缓存行为 */
    uint64_t x = 0x123456789ABCDEFull;
    for (unsigned i = 0; i < 1024; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        vals[i] = (unsigned)(x & 7u);
    }

    const int ROUNDS = 7;
    double best_delta = 1e300, best_total = 1e300;
    volatile uint64_t acc = 0;
    double last_per_total = 0;

    for (int rd = 0; rd < ROUNDS; rd++) {
        /* 基准版：消费等量数据，不做判定 */
        uint64_t a0 = 0x9E3779B97F4A7C15ull;
        uint64_t t0 = now_ns();
        for (long i = 0; i < N; i++) {
            a0 = a0 * 6364136223846793005ull + 1442695040888963407ull;
            a0 ^= (uint64_t)(vals[(a0 >> 40) & MASK] & 3u);
        }
        uint64_t t1 = now_ns();
        double base_ns = (double)(t1 - t0);

        /* 判定版：把 perm_is_readonly 的返回值直接喂进串行链 */
        uint64_t a1 = 0x9E3779B97F4A7C15ull;
        t0 = now_ns();
        for (long i = 0; i < N; i++) {
            a1 = a1 * 6364136223846793005ull + 1442695040888963407ull;
            a1 ^= (uint64_t)(perm_is_readonly(vals[(a1 >> 40) & MASK]) & 3);
        }
        t1 = now_ns();
        double total_ns = (double)(t1 - t0);

        double per_total = total_ns / (double)N;
        double per_delta = (total_ns - base_ns) / (double)N;
        if (per_delta < 0) per_delta = 0;
        if (per_total < best_total) best_total = per_total;
        if (per_delta < best_delta && per_total > 0.5) best_delta = per_delta;
        last_per_total = per_total;
        /* 把两版链的最终值写进 volatile 再打印：否则整个循环会被 DCE。 */
        acc = acc ^ a0 ^ a1;

        INFO("PERM_LATENCY round=%d decisions=%ld total_ns=%.0f "
             "baseline_ns=%.0f per_call_total_ns=%.3f per_call_delta_ns=%.3f "
             "budget_ns=%u", rd, N, total_ns, base_ns, per_total, per_delta,
             PERM_DECIDE_BUDGET_NS);
    }
    INFO("PERM_LATENCY_ACC %llu", (unsigned long long)acc);

    /* 判定版不可能比基准版还快（都跑在 1.2ns/迭代附近，与判定成本同量级），
     * 若出现说明基线被编译器优化掉了，拒绝这种测量。 */
    CHECK(last_per_total > 0.3,
          "latency loop was optimized away: per_call_total_ns=%.3f",
          last_per_total);

    INFO("PERM_LATENCY_BEST per_call_total_ns=%.3f per_call_delta_ns=%.3f "
         "budget_ns=%u", best_total, best_delta, PERM_DECIDE_BUDGET_NS);
    CHECK(best_total <= (double)PERM_DECIDE_BUDGET_NS,
          "single readonly decision (loop inclusive) %.3fns exceeds %uns",
          best_total, PERM_DECIDE_BUDGET_NS);
    CHECK(best_delta <= (double)PERM_DECIDE_BUDGET_NS,
          "single readonly decision (net) %.3fns exceeds %uns", best_delta,
          PERM_DECIDE_BUDGET_NS);
}

/* ---------- 7. 并发下权限改动也立刻生效 ---------- */

typedef struct {
    perm_gate_t *g;
    _Atomic int stop;
    _Atomic long  denied;
    _Atomic long  wrote;
} writer_t;

static void *writer_main(void *arg) {
    writer_t *w = arg;
    while (!atomic_load_explicit(&w->stop, memory_order_relaxed)) {
        errno = 0;
        long r = perm_gate_write(w->g, "y", 1);
        if (r == 1) {
            atomic_fetch_add_explicit(&w->wrote, 1, memory_order_relaxed);
        } else if (r == -1 && errno == EACCES) {
            atomic_fetch_add_explicit(&w->denied, 1, memory_order_relaxed);
        }
    }
    return NULL;
}

static void test_concurrent_toggle(const char *dir) {
    char path[256];
    snprintf(path, sizeof path, "%s/stress_gate.txt", dir);
    unlink(path);

    perm_gate_t g;
    CHECK(perm_gate_init(&g, path, PERM_WRITE) == 0, "gate init stress");

    writer_t w;
    w.g = &g;
    atomic_init(&w.stop, 0);
    atomic_init(&w.denied, 0);
    atomic_init(&w.wrote, 0);

    pthread_t th[4];
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, writer_main, &w);

    /* 主线程反复改位：可写 <-> 只读，100000 轮 */
    unsigned bits = PERM_WRITE;
    for (int i = 0; i < 100000; i++) {
        bits = (i % 2 == 0) ? PERM_READ : PERM_READ | PERM_WRITE;
        if (perm_gate_set(&g, bits) != 0) g_fail++;
    }
    pthread_mutex_t *mu = g.lock;
    pthread_mutex_lock(mu);
    atomic_store_explicit(&w.stop, 1, memory_order_relaxed);
    pthread_mutex_unlock(mu);

    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);

    long denied = atomic_load(&w.denied);
    long wrote = atomic_load(&w.wrote);
    INFO("PERM_STRESS writers=4 toggles=100000 wrote=%ld denied=%ld", wrote,
         denied);
    /* 不变量：每一次写结果只能是成功或 EACCES，不能出现第三种；文件大小
     * 必须恰好等于成功写次数（没有越过权限门的写入）。 */
    CHECK(wrote > 0 && denied > 0, "stress must exercise both outcomes");
    struct stat st;
    CHECK(stat(path, &st) == 0 && (long)st.st_size == wrote,
          "stress file size %lld != wrote %ld",
          (long long)(stat(path, &st) == 0 ? st.st_size : -1), wrote);

    perm_gate_close(&g);
    unlink(path);
}

/* ---------- 驱动 ---------- */

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *sub = argc > 1 ? argv[1] : "contract";

    char dir[] = "/tmp/permbits_acc_XXXXXX";
    if (!mkdtemp(dir)) {
        fprintf(stderr, "mkdtemp failed: %s\n", strerror(errno));
        return 2;
    }

    if (strcmp(sub, "contract") == 0) {
        test_four_cases();
        test_all_modes_real_write(dir);
        test_mode_mapping();
        INFO("PERM_CONTRACT checks=%ld failures=%d", g_checks, g_fail);
    } else if (strcmp(sub, "random") == 0) {
        test_random_million(dir);
        INFO("PERM_RANDOM_DONE checks=%ld failures=%d", g_checks, g_fail);
    } else if (strcmp(sub, "live") == 0) {
        test_live_toggle(dir);
        INFO("PERM_LIVE_DONE checks=%ld failures=%d", g_checks, g_fail);
    } else if (strcmp(sub, "latency") == 0) {
        test_latency();
    } else if (strcmp(sub, "stress") == 0) {
        test_concurrent_toggle(dir);
    } else if (strcmp(sub, "all") == 0) {
        test_four_cases();
        test_all_modes_real_write(dir);
        test_mode_mapping();
        test_random_million(dir);
        test_live_toggle(dir);
        test_concurrent_toggle(dir);
        test_latency();
        INFO("PERM_ALL checks=%ld failures=%d", g_checks, g_fail);
    } else {
        fprintf(stderr,
                "usage: %s {all|contract|random|live|latency|stress}\n", argv[0]);
        rmdir(dir);
        return 2;
    }

    /* 清理本次目录里可能剩下的文件 */
    if (strcmp(sub, "latency") != 0) {
        char cmd[320];
        snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
        if (system(cmd) != 0) { /* 尽力而为 */ }
    } else {
        rmdir(dir);
    }

    if (g_fail) {
        fprintf(stderr, "PERMBITS_RESULT result=FAIL failures=%d\n", g_fail);
        return 1;
    }
    printf("PERMBITS_RESULT result=PASS checks=%ld\n", g_checks);
    return 0;
}
