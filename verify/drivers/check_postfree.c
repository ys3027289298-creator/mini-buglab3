/* verify/drivers/check_postfree.c
 *
 * 验收结果 1（释放后读的返回检查）的驱动程序，同时产出结果 4 所需的
 * 顺序日志（JSONL）。同一个驱动分别链接：
 *   - 重做后的容器（src/dangling.c，b->s 释放置空 + box_get 判空）
 *   - 仓库 HEAD 的原始缺陷容器（verify/ref/dangling.c，只 free 不置空、不判空）
 * 由运行脚本以 --impl fixed|ref 区分标签（实现由链接决定）。
 *
 * 两种驱动节奏：
 *   --mode hf : 高频紧循环，每箱 200000 次存活读 + 200000 次释放后读；
 *   --mode lf : 低频分步，步骤间 sleep，并在释放后【不做任何再分配】，
 *               等待 --delay 秒（默认 3s）再做延迟读（“隔几秒再读就露”）。
 *
 * 退出码：契约全部满足为 0；观察到释放后仍读到非空指针等违约为 3；
 * 用法/IO 错误为 2。
 */
#define _GNU_SOURCE
#include "dangling.h"
#include "boxlog.h"

#include <getopt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MARKER_TEXT "STALE-STRING-BEFORE-RELEASE-0123456789-ABCDEF"
#define HELLO_TEXT  "hello"
/* MARKER 长度 45；glibc 小容器 free 时 tcache 只覆写用户区前 16 字节
 * (next+key)，该针脚位于偏移 20，释放并等待数秒后仍应残留在旧缓冲里，
 * 用于在【原始缺陷实现】上证明“隔几秒再读仍能读出释放前的字符串尾巴”。 */
#define RESIDUAL_NEEDLE "RELEASE-0123456789-ABCDEF"

typedef struct {
    const char *name;
    const char *text;
    size_t text_len;
    int inspect_residual; /* 仅长 marker 箱做残留扫描 */
} case_spec_t;

typedef struct {
    const char *box_name;
    const char *text;
    size_t text_len;
    int set_ok;
    size_t set_len;
    uint64_t alive_reads;
    uint64_t alive_matches;
    uint64_t alive_mismatches;
    uint64_t postfree_reads;
    uint64_t postfree_null;
    uint64_t postfree_nonnull;
    int immediate_null;
    uint64_t lf_repeat_reads;
    int delayed_performed;
    double delay_s;
    uint64_t delayed_wait_ns;
    int delayed_null;
    int residual_seen_immediate;
    int needle_found_immediate;
    int residual_seen_delayed;
    int needle_found_delayed;
    uint64_t first_dangling_ptr;
    char first_bytes_hex[192];
} box_result_t;

static uint64_t now_ns(void) { return boxlog_now_ns(); }

static void sleep_ns(uint64_t ns) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    while (nanosleep(&ts, &ts) != 0) { /* 被信号打断则继续睡剩余时间 */ }
}

static void hex_bytes(const unsigned char *p, size_t n, char *out, size_t cap) {
    static const char hx[] = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < n && o + 3 < cap; i++) {
        out[o++] = hx[p[i] >> 4];
        out[o++] = hx[p[i] & 0x0f];
    }
    out[o] = '\0';
}

static int contains_needle(const unsigned char *hay, size_t haylen,
                          const char *needle) {
    size_t nl = strlen(needle);
    if (nl == 0 || haylen < nl) return 0;
    for (size_t i = 0; i + nl <= haylen; i++) {
        if (memcmp(hay + i, needle, nl) == 0) return 1;
    }
    return 0;
}

/* 对原始缺陷实现返回的悬垂指针做一次取证读取（仅 ref/plain 构建会走到）。 */
static void inspect_residual(box_result_t *r, const char *p, int delayed) {
    const unsigned char *u = (const unsigned char *)p;
    r->first_dangling_ptr = (uint64_t)(uintptr_t)p;
    hex_bytes(u, r->text_len + 1, r->first_bytes_hex, sizeof r->first_bytes_hex);
    int found = contains_needle(u, r->text_len, RESIDUAL_NEEDLE);
    if (delayed) {
        r->residual_seen_delayed = 1;
        r->needle_found_delayed = found;
    } else {
        r->residual_seen_immediate = 1;
        r->needle_found_immediate = found;
    }
}

static void account_alive(box_result_t *r, const char *p) {
    r->alive_reads++;
    if (p != NULL && strcmp(p, r->text) == 0) r->alive_matches++;
    else r->alive_mismatches++;
}

static void account_postfree(box_result_t *r, const char *p) {
    r->postfree_reads++;
    if (p == NULL) {
        r->postfree_null++;
    } else {
        r->postfree_nonnull++;
        if (r->first_dangling_ptr == 0)
            r->first_dangling_ptr = (uint64_t)(uintptr_t)p;
    }
}

static void run_hf(const case_spec_t *cs, box_result_t *r, boxlog_t *log,
                   const char *impl, uint64_t iters) {
    strbox_t b;
    box_init(&b);
    boxlog_event(log, cs->name, "init", "init", "ok", 0, 1);

    r->set_ok = box_set(&b, cs->text) ? 1 : 0;
    r->set_len = cs->text_len;
    boxlog_event(log, cs->name, "alive", "set",
                 r->set_ok ? "ok" : "fail", cs->text_len, 1);

    for (uint64_t i = 0; i < iters; i++) {
        account_alive(r, box_get(&b));
    }
    boxlog_event(log, cs->name, "hf-alive-batch", "get",
                  r->alive_mismatches == 0 ? "ok" : "violation",
                  cs->text_len, iters);

    box_free(&b);
    boxlog_event(log, cs->name, "release", "free", "ok", 0, 1);

    const char *first_dangling = NULL;
    for (uint64_t i = 0; i < iters; i++) {
        const char *p = box_get(&b);
        account_postfree(r, p);
        if (p != NULL && first_dangling == NULL) first_dangling = p;
    }
    boxlog_event(log, cs->name, "hf-postfree-batch", "get",
                 r->postfree_nonnull == 0 ? "null" : "violation",
                 0, iters);

    const char *imm = box_get(&b);
    account_postfree(r, imm);
    r->immediate_null = (imm == NULL);
    boxlog_event(log, cs->name, "postfree-immediate", "get",
                 imm == NULL ? "null" : "violation", 0, 1);

    if (strcmp(impl, "ref") == 0 && cs->inspect_residual && first_dangling) {
        inspect_residual(r, first_dangling, 0);
    }
    /* 不做收尾 free：场景中的 box_free 就是被测的“释放”事件；
     * fixed 实现此后 b->s 已为 NULL，ref 实现则保留悬垂状态作为对照证据，
     * 进程退出由 OS 回收。再 free 一次会在 ref 上构成真实 double-free，
     * 干扰“释放后读”这一被测现象。 */
}

static void run_lf(const case_spec_t *cs, box_result_t *r, boxlog_t *log,
                   const char *impl, double delay_s, uint64_t repeats,
                   uint64_t pace_ns) {
    strbox_t b;
    box_init(&b);
    boxlog_event(log, cs->name, "init", "init", "ok", 0, 1);

    sleep_ns(pace_ns); /* 低频驱动：步骤间留出真实时间间隔 */

    r->set_ok = box_set(&b, cs->text) ? 1 : 0;
    r->set_len = cs->text_len;
    boxlog_event(log, cs->name, "pace-set", "set",
                 r->set_ok ? "ok" : "fail", cs->text_len, 1);

    const char *alive = box_get(&b);
    account_alive(r, alive);
    boxlog_event(log, cs->name, "alive", "get",
                 (alive != NULL && strcmp(alive, cs->text) == 0) ? "ok"
                                                                : "violation",
                 cs->text_len, 1);

    sleep_ns(pace_ns);

    box_free(&b);
    boxlog_event(log, cs->name, "release", "free", "ok", 0, 1);

    /* 释放后立即读一次：重做后的实现必须返回 NULL。 */
    const char *imm = box_get(&b);
    account_postfree(r, imm);
    r->immediate_null = (imm == NULL);
    boxlog_event(log, cs->name, "postfree-immediate", "get",
                 imm == NULL ? "null" : "violation", 0, 1);
    if (strcmp(impl, "ref") == 0 && cs->inspect_residual && imm) {
        inspect_residual(r, imm, 0);
    }

    /* 一小段低频重复读，行为必须与单次读一致。 */
    for (uint64_t i = 0; i < repeats; i++) {
        account_postfree(r, box_get(&b));
    }
    r->lf_repeat_reads = repeats;
    boxlog_event(log, cs->name, "lf-postfree-repeat", "get",
                 r->postfree_nonnull == 0 ? "null" : "violation", 0, repeats);

    /* 关键：释放后不马上再分配，安静等待 delay 秒，再读。
     * 期间本进程不做任何同尺寸分配，旧缓冲若被误用就会在这里露出来。 */
    r->delayed_performed = 1;
    r->delay_s = delay_s;
    uint64_t t0 = now_ns();
    sleep_ns((uint64_t)(delay_s * 1e9));
    r->delayed_wait_ns = now_ns() - t0;

    const char *late = box_get(&b);
    account_postfree(r, late);
    r->delayed_null = (late == NULL);
    boxlog_event(log, cs->name, "postfree-delayed", "get",
                 late == NULL ? "null" : "violation", 0, 1);
    if (strcmp(impl, "ref") == 0 && cs->inspect_residual && late) {
        inspect_residual(r, late, 1);
    }
    /* 同上：不在场景结束时二次 box_free。 */
}

static void write_summary(const char *path, const char *impl, const char *mode,
                          double delay_s, uint64_t iters,
                          const box_result_t *rs, size_t ncases,
                          int contract_pass) {
    FILE *f = fopen(path, "w");
    if (!f) { perror("summary fopen"); exit(2); }
    fprintf(f, "{\n");
    fprintf(f, "  \"tool\": \"check_postfree\",\n");
    fprintf(f, "  \"impl\": \"%s\",\n", impl);
    fprintf(f, "  \"mode\": \"%s\",\n", mode);
    fprintf(f, "  \"delay_seconds\": %.3f,\n", delay_s);
    fprintf(f, "  \"hf_iters\": %llu,\n", (unsigned long long)iters);
    fprintf(f, "  \"contract_pass\": %s,\n", contract_pass ? "true" : "false");
    fprintf(f, "  \"boxes\": [\n");
    for (size_t i = 0; i < ncases; i++) {
        const box_result_t *r = &rs[i];
        fprintf(f, "    {\n");
        fprintf(f, "      \"box\": \"%s\",\n", r->box_name);
        fprintf(f, "      \"set_ok\": %s,\n", r->set_ok ? "true" : "false");
        fprintf(f, "      \"set_len\": %zu,\n", r->set_len);
        fprintf(f, "      \"alive_reads\": %llu,\n",
                (unsigned long long)r->alive_reads);
        fprintf(f, "      \"alive_matches\": %llu,\n",
                (unsigned long long)r->alive_matches);
        fprintf(f, "      \"alive_mismatches\": %llu,\n",
                (unsigned long long)r->alive_mismatches);
        fprintf(f, "      \"postfree_reads\": %llu,\n",
                (unsigned long long)r->postfree_reads);
        fprintf(f, "      \"postfree_null\": %llu,\n",
                (unsigned long long)r->postfree_null);
        fprintf(f, "      \"postfree_nonnull\": %llu,\n",
                (unsigned long long)r->postfree_nonnull);
        fprintf(f, "      \"immediate_postfree_null\": %s,\n",
                r->immediate_null ? "true" : "false");
        fprintf(f, "      \"lf_repeat_reads\": %llu,\n",
                (unsigned long long)r->lf_repeat_reads);
        fprintf(f, "      \"delayed_performed\": %s,\n",
                r->delayed_performed ? "true" : "false");
        fprintf(f, "      \"delayed_wait_ns\": %llu,\n",
                (unsigned long long)r->delayed_wait_ns);
        fprintf(f, "      \"delayed_postfree_null\": %s,\n",
                r->delayed_null ? "true" : "false");
        fprintf(f, "      \"ref_dangling_ptr\": \"0x%llx\",\n",
                (unsigned long long)r->first_dangling_ptr);
        fprintf(f, "      \"ref_first_bytes_hex\": \"%s\",\n",
                r->first_bytes_hex[0] ? r->first_bytes_hex : "");
        fprintf(f, "      \"ref_residual_immediate\": %s,\n",
                r->residual_seen_immediate ? "true" : "false");
        fprintf(f, "      \"ref_needle_found_immediate\": %s,\n",
                r->needle_found_immediate ? "true" : "false");
        fprintf(f, "      \"ref_residual_delayed\": %s,\n",
                r->residual_seen_delayed ? "true" : "false");
        fprintf(f, "      \"ref_needle_found_delayed\": %s\n",
                r->needle_found_delayed ? "true" : "false");
        fprintf(f, "    }%s\n", i + 1 < ncases ? "," : "");
    }
    fprintf(f, "  ]\n}\n");
    fclose(f);
}

static void usage(const char *argv0) {
    fprintf(stderr,
            "usage: %s --impl fixed|ref --mode hf|lf "
            "--log PATH --summary PATH [--delay S] [--hf-iters N] "
            "[--lf-repeats N] [--pace-ms N]\n", argv0);
}

int main(int argc, char **argv) {
    const char *impl = NULL, *mode = NULL, *logpath = NULL, *summary = NULL;
    double delay_s = 3.0;
    uint64_t hf_iters = 200000;
    uint64_t lf_repeats = 16;
    uint64_t pace_ms = 200;

    static struct option opts[] = {
        {"impl", required_argument, 0, 'i'},
        {"mode", required_argument, 0, 'm'},
        {"log", required_argument, 0, 'l'},
        {"summary", required_argument, 0, 's'},
        {"delay", required_argument, 0, 'd'},
        {"hf-iters", required_argument, 0, 'H'},
        {"lf-repeats", required_argument, 0, 'R'},
        {"pace-ms", required_argument, 0, 'P'},
        {"help", no_argument, 0, 'h'},
        {0, 0, 0, 0},
    };
    int c;
    while ((c = getopt_long(argc, argv, "i:m:l:s:d:H:R:P:h", opts, NULL)) != -1) {
        switch (c) {
        case 'i': impl = optarg; break;
        case 'm': mode = optarg; break;
        case 'l': logpath = optarg; break;
        case 's': summary = optarg; break;
        case 'd': delay_s = atof(optarg); break;
        case 'H': hf_iters = strtoull(optarg, NULL, 10); break;
        case 'R': lf_repeats = strtoull(optarg, NULL, 10); break;
        case 'P': pace_ms = strtoull(optarg, NULL, 10); break;
        case 'h': usage(argv[0]); return 0;
        default: usage(argv[0]); return 2;
        }
    }
    if (!impl || !mode || !logpath || !summary ||
        (strcmp(impl, "fixed") != 0 && strcmp(impl, "ref") != 0) ||
        (strcmp(mode, "hf") != 0 && strcmp(mode, "lf") != 0)) {
        usage(argv[0]);
        return 2;
    }

    boxlog_t log;
    if (boxlog_open(&log, logpath, mode, impl) != 0) {
        fprintf(stderr, "cannot open log %s: ", logpath);
        perror("fopen");
        return 2;
    }

    case_spec_t cases[2] = {
        {"box-hello", HELLO_TEXT, strlen(HELLO_TEXT), 0},
        {"box-marker", MARKER_TEXT, strlen(MARKER_TEXT), 1},
    };
    box_result_t results[2];
    memset(results, 0, sizeof results);
    for (size_t i = 0; i < 2; i++) {
        results[i].box_name = cases[i].name;
        results[i].text = cases[i].text;
        results[i].text_len = cases[i].text_len;
    }

    uint64_t t_start = now_ns();
    for (size_t i = 0; i < 2; i++) {
        if (strcmp(mode, "hf") == 0) {
            run_hf(&cases[i], &results[i], &log, impl, hf_iters);
        } else {
            run_lf(&cases[i], &results[i], &log, impl, delay_s,
                   lf_repeats, pace_ms * 1000000ull);
        }
    }
    uint64_t t_end = now_ns();
    boxlog_close(&log);

    int pass = 1;
    for (size_t i = 0; i < 2; i++) {
        const box_result_t *r = &results[i];
        if (!r->set_ok || r->alive_mismatches != 0 ||
            r->postfree_nonnull != 0 || !r->immediate_null) {
            pass = 0;
        }
        if (strcmp(mode, "lf") == 0 && !r->delayed_null) pass = 0;
        printf("check_postfree impl=%s mode=%s box=%s alive=%llu/%llu match "
               "postfree null=%llu nonnull=%llu immediate_null=%d",
               impl, mode, cases[i].name,
               (unsigned long long)r->alive_matches,
               (unsigned long long)r->alive_reads,
               (unsigned long long)r->postfree_null,
               (unsigned long long)r->postfree_nonnull,
               r->immediate_null);
        if (strcmp(mode, "lf") == 0) {
            printf(" delayed_wait_ms=%.1f delayed_null=%d"
                   " ref_needle_delayed=%d",
                   r->delayed_wait_ns / 1e6, r->delayed_null,
                   r->needle_found_delayed);
        }
        if (strcmp(impl, "ref") == 0 && r->first_dangling_ptr) {
            printf(" dangling_ptr=0x%llx bytes='%s'",
                   (unsigned long long)r->first_dangling_ptr,
                   r->first_bytes_hex);
        }
        printf("\n");
    }
    printf("check_postfree impl=%s mode=%s elapsed_ms=%.3f contract_pass=%d\n",
           impl, mode, (t_end - t_start) / 1e6, pass);

    write_summary(summary, impl, mode, delay_s, hf_iters,
                  results, 2, pass);
    return pass ? 0 : 3;
}
