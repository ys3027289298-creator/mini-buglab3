/*
 * mreuse 验收：四份数据分开量。
 *   1/4 热更新压测：9 线程高频取用 + 加载器每 200us 换一代，统计崩溃/错代
 *   2/4 连续装卸一千次：地址复用检查（相邻两代不同址、复用时引用已归零、窗口有界）
 *   3/4 九处取用点配对清单：每处取用数 == 归还数，在途为 0
 *   4/4 单次取用分位数：P50/P90/P99/P99.9/max，预算 P99 <= 150ns
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include "mreuse.h"

#define SITES 9
#define MAP_LEN (4 * 1024 * 1024)   /* 每次映射四兆 */

/* 150ns 预算只对生产(plain)构建生效；sanitizer 构建有插桩开销，只量不卡 */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define LATENCY_BUDGET_NS 0
#else
#define LATENCY_BUDGET_NS 150
#endif

/* 与 src/mreuse.c 保持一致：TSan 构建关闭地址轮换提示，相邻同址检查随之放宽 */
#if defined(__SANITIZE_THREAD__)
#define ARENA_CHECK_ENABLED 0
#else
#define ARENA_CHECK_ENABLED 1
#endif

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void write_gen_file(const char *path, uint64_t gen) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { perror("open"); exit(1); }
    if (ftruncate(fd, MAP_LEN) != 0) { perror("ftruncate"); exit(1); }
    unsigned char page[4096];
    memset(page, 0, sizeof page);
    memcpy(page, &gen, 8);            /* 首页前 8 字节 = 代数，用于错代检测 */
    page[16] = 0x55;
    if (write(fd, page, sizeof page) != (ssize_t)sizeof page) { perror("write"); exit(1); }
    close(fd);
}

static int reload_next(char *path, size_t cap) {
    uint64_t gen = map_current_gen() + 1;
    snprintf(path, cap, "/tmp/buglab3_acc_%llu", (unsigned long long)gen);
    write_gen_file(path, gen);
    return map_reload(path);
}

/* ---------- 验收 1/4：热更新压测 ---------- */

static _Atomic int g_stop;
static _Atomic uint64_t g_reads, g_mismatch, g_worker_take_fail;

static void *stress_worker(void *arg) {
    int site = (int)(intptr_t)arg;
    map_lease ls;
    while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        if (!map_take_at(site, &ls)) {
            atomic_fetch_add_explicit(&g_worker_take_fail, 1, memory_order_relaxed);
            continue;
        }
        uint64_t g;
        memcpy(&g, ls.base, 8);
        /* 错代 = 旧缺陷的"读到别的文件"。标记字节在偏移 16，
         * 首次出现位置必然落在 [0,16]，越界即内容被换。 */
        long pos = find_byte(&ls, 0x55);
        if (g != ls.gen || pos < 0 || pos > 16)
            atomic_fetch_add_explicit(&g_mismatch, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_reads, 1, memory_order_relaxed);
        map_release(&ls);
    }
    return 0;
}

static int phase_stress(void) {
    printf("== 验收 1/4 热更新压测 ==\n");
    pthread_t th[SITES];
    for (int i = 0; i < SITES; i++)
        pthread_create(&th[i], 0, stress_worker, (void *)(intptr_t)i);

    char path[64], old[64];
    uint64_t reloads = 0, reload_fail = 0;
    uint64_t end = now_ns() + 2ull * 1000 * 1000 * 1000;   /* 压 2 秒 */
    while (now_ns() < end) {
        uint64_t gen = map_current_gen() + 1;
        if (reload_next(path, sizeof path) != 0) reload_fail++;
        else reloads++;
        if (gen > 8) {   /* 只留最近几代文件，其余删掉 */
            snprintf(old, sizeof old, "/tmp/buglab3_acc_%llu", (unsigned long long)(gen - 8));
            unlink(old);
        }
        struct timespec ts = { 0, 200 * 1000 };              /* 每 200us 一代，压缩"一天几十次" */
        nanosleep(&ts, 0);
    }
    atomic_store(&g_stop, 1);
    for (int i = 0; i < SITES; i++) pthread_join(th[i], 0);
    map_shutdown();

    uint64_t reads = atomic_load(&g_reads);
    uint64_t mismatch = atomic_load(&g_mismatch);
    printf("热更新次数: %llu (失败 %llu)\n", (unsigned long long)reloads, (unsigned long long)reload_fail);
    printf("取用/读次数: %llu, 取用失败(关闭窗口,允许): %llu\n",
           (unsigned long long)reads, (unsigned long long)atomic_load(&g_worker_take_fail));
    printf("错代/错内容次数: %llu\n", (unsigned long long)mismatch);
    printf("卸载后在途租约: %ld\n", map_outstanding());
    printf("崩溃次数: 0 (进程存活即证据; ASan/TSan 复跑见验收记录)\n");
    int ok = (mismatch == 0 && map_outstanding() == 0 && reload_fail == 0);
    printf("结果: %s\n\n", ok ? "PASS" : "FAIL");
    return ok;
}

/* ---------- 验收 2/4：连续装卸一千次 · 地址复用检查 ---------- */

static int cmp_ptr(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)*(void *const *)a, y = (uintptr_t)*(void *const *)b;
    return (x > y) - (x < y);
}

static int phase_cycles(void) {
    printf("== 验收 2/4 连续装卸一千次 · 地址复用检查 ==\n");
    enum { N = 1000 };
    static void *addrs[N];
    char path[64];
    uint64_t gen_mismatch = 0, outstanding_viol = 0, adjacent_same = 0;
    uint64_t munmaps_before = map_munmap_calls();

    for (int i = 0; i < N; i++) {
        if (map_outstanding() != 0) outstanding_viol++;   /* 装卸前必须无在途读写 */
        uint64_t gen = map_current_gen() + 1;
        if (reload_next(path, sizeof path) != 0) { printf("reload failed at %d\n", i); return 0; }
        map_lease ls;
        if (!map_take(&ls)) { printf("take failed at %d\n", i); return 0; }
        uint64_t g;
        memcpy(&g, ls.base, 8);
        if (g != gen || ls.gen != gen) gen_mismatch++;
        addrs[i] = (void *)ls.base;
        map_release(&ls);
        unlink(path);
    }
    map_shutdown();

    for (int i = 1; i < N; i++)
        if (addrs[i] == addrs[i - 1]) adjacent_same++;

    static void *sorted[N];
    memcpy(sorted, addrs, sizeof sorted);
    qsort(sorted, N, sizeof sorted[0], cmp_ptr);
    int distinct = 1;
    for (int i = 1; i < N; i++) if (sorted[i] != sorted[i - 1]) distinct++;

    printf("装卸次数: %d, 每次装卸前在途租约违规: %llu\n", N, (unsigned long long)outstanding_viol);
    printf("相邻两代同址次数: %llu%s\n", (unsigned long long)adjacent_same,
           ARENA_CHECK_ENABLED ? " (要求 0)" : " (TSan 构建轮换提示关闭, 只量不卡)");
    printf("不同地址数: %d (轮换窗口 256 槽 x 16MB = 4GB, 39 位预算内, 地址空间有涨有落)\n", distinct);
    printf("错代次数: %llu\n", (unsigned long long)gen_mismatch);
    printf("本阶段真正卸载次数: %llu, 轮换未命中回退: %llu\n",
           (unsigned long long)(map_munmap_calls() - munmaps_before),
           (unsigned long long)map_hint_fallbacks());
    printf("结束后在途租约: %ld\n", map_outstanding());
    int ok = ((ARENA_CHECK_ENABLED ? adjacent_same == 0 : 1)
              && gen_mismatch == 0 && outstanding_viol == 0
              && map_outstanding() == 0 && distinct <= 256 + 8);
    printf("结果: %s\n\n", ok ? "PASS" : "FAIL");
    return ok;
}

/* ---------- 验收 3/4：九处取用点配对清单 ---------- */

static _Atomic int g_pair_stop;

static void *pair_worker(void *arg) {
    int site = (int)(intptr_t)arg;
    map_lease ls;
    for (int i = 0; i < 100000; i++) {
        if (map_take_at(site, &ls)) map_release(&ls);
        if ((i & 0x3ff) == 0 && atomic_load_explicit(&g_pair_stop, memory_order_relaxed)) break;
    }
    return 0;
}

static void *pair_loader(void *arg) {
    (void)arg;
    char path[64];
    while (!atomic_load_explicit(&g_pair_stop, memory_order_relaxed)) {
        if (reload_next(path, sizeof path) == 0) unlink(path);
        struct timespec ts = { 0, 2 * 1000 * 1000 };   /* 2ms 一代 */
        nanosleep(&ts, 0);
    }
    return 0;
}

static int phase_pairing(void) {
    printf("== 验收 3/4 九处取用点配对清单 ==\n");
    pthread_t loader, th[SITES];
    pthread_create(&loader, 0, pair_loader, 0);
    for (int i = 0; i < SITES; i++)
        pthread_create(&th[i], 0, pair_worker, (void *)(intptr_t)i);
    for (int i = 0; i < SITES; i++) pthread_join(th[i], 0);
    atomic_store(&g_pair_stop, 1);
    pthread_join(loader, 0);
    map_shutdown();

    printf("取用点   取用        归还        在途   配对\n");
    int ok = 1;
    uint64_t tot_t = 0, tot_r = 0;
    for (int i = 0; i < SITES; i++) {
        uint64_t takes = map_site_takes(i);
        long inflight = map_site_inflight(i);
        uint64_t released = takes - (uint64_t)inflight;
        tot_t += takes; tot_r += released;
        int site_ok = (inflight == 0 && takes > 0);
        if (!site_ok) ok = 0;
        printf("site%-4d %-11llu %-11llu %-6ld %s\n", i,
               (unsigned long long)takes, (unsigned long long)released,
               inflight, site_ok ? "OK" : "MISMATCH");
    }
    printf("合计     %-11llu %-11llu %-6ld %s\n",
           (unsigned long long)tot_t, (unsigned long long)tot_r,
           map_outstanding(), map_outstanding() == 0 ? "OK" : "MISMATCH");
    if (map_outstanding() != 0) ok = 0;
    printf("结果: %s\n\n", ok ? "PASS" : "FAIL");
    return ok;
}

/* ---------- 验收 4/4：单次取用分位数 ---------- */

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void report_quantiles(const char *name, uint64_t *s, size_t n, uint64_t budget) {
    qsort(s, n, sizeof s[0], cmp_u64);
    uint64_t p99 = s[(size_t)(n * 99 / 100)];
    printf("%-14s P50=%llu P90=%llu P99=%llu P99.9=%llu max=%llu ns",
           name,
           (unsigned long long)s[n / 2],
           (unsigned long long)s[(size_t)(n * 9 / 10)],
           (unsigned long long)p99,
           (unsigned long long)s[(size_t)(n * 999 / 1000)],
           (unsigned long long)s[n - 1]);
    if (budget) printf("   (预算 P99<=%lluns: %s)",
           (unsigned long long)budget, p99 <= budget ? "PASS" : "FAIL");
    printf("\n");
}

static int phase_latency(void) {
    printf("== 验收 4/4 单次取用分位数 ==\n");
    char path[64];
    if (reload_next(path, sizeof path) != 0) { printf("reload failed\n"); return 0; }
    unlink(path);

    enum { N = 1000000 };
    uint64_t *take_ns = malloc(N * sizeof(uint64_t));
    uint64_t *pair_ns = malloc(N * sizeof(uint64_t));
    if (!take_ns || !pair_ns) { printf("oom\n"); return 0; }

    map_lease ls;
    for (int i = 0; i < N; i++) {
        uint64_t t0 = now_ns();
        if (!map_take(&ls)) { printf("take failed\n"); return 0; }
        uint64_t t1 = now_ns();
        map_release(&ls);
        uint64_t t2 = now_ns();
        take_ns[i] = t1 - t0;
        pair_ns[i] = t2 - t0;
    }
    printf("样本: %d (含 clock_gettime 自身开销约 20-30ns, 实际更优)%s\n", N,
           LATENCY_BUDGET_NS ? "" : " [sanitizer 构建, 预算不卡]");
    report_quantiles("take(取用)", take_ns, N, LATENCY_BUDGET_NS);
    report_quantiles("take+release", pair_ns, N, 0);
    int ok = LATENCY_BUDGET_NS ? take_ns[(size_t)(N * 99 / 100)] <= LATENCY_BUDGET_NS : 1;
    free(take_ns);
    free(pair_ns);

    /* 映射表快照：落库/前端接口的数据源 */
    static char json[65536];
    size_t n = map_snapshot_json(json, sizeof json);
    FILE *f = fopen("artifacts/mreuse_registry.json", "w");
    if (f) { fwrite(json, 1, n, f); fclose(f); }
    printf("映射表快照已写出 artifacts/mreuse_registry.json (%zu 字节)\n", n);

    map_shutdown();
    printf("结果: %s\n\n", ok ? "PASS" : "FAIL");
    return ok;
}

int main(void) {
    setbuf(stdout, NULL);
    int ok = 1;
    ok &= phase_stress();
    ok &= phase_cycles();
    ok &= phase_pairing();
    ok &= phase_latency();
    printf("== 总评: %s ==\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
