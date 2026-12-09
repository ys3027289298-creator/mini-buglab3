#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "pathjoin.h"

static int failures = 0;

#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* 逐字符数斜杠 */
static size_t count_slash(const char *s) {
    size_t n = 0;
    for (; *s; s++) if (*s == '/') n++;
    return n;
}

/* 固定用例：四种边界组合都只出一个斜杠，且内容正确 */
static void fixed_cases(void) {
    struct { const char *dir; const char *name; const char *want; } cases[] = {
        { "/a",   "b",    "/a/b" },
        { "/a/",  "b",    "/a/b" },
        { "/a",   "/b",   "/a/b" },
        { "/a/",  "/b",   "/a/b" },
        { "/a//", "//b",  "/a/b" },
        { "/",    "b",    "/b"  },
        { "/",    "/b",   "/b"  },
        { "",     "b",    "/b"  },   /* 空目录也保留中间这一个斜杠 */
        { "",     "",     "/"   },
        { "/a",   "",     "/a/" },   /* 空名字：目录后保留一个斜杠 */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char out[64];
        int r = join_path(out, sizeof out, cases[i].dir, cases[i].name);
        CHECK(r == 1, "fixed r=%d dir='%s' name='%s'", r, cases[i].dir, cases[i].name);
        CHECK(strcmp(out, cases[i].want) == 0,
              "fixed dir='%s' name='%s' got='%s' want='%s'",
              cases[i].dir, cases[i].name, out, cases[i].want);
        CHECK(strstr(out, "//") == NULL, "fixed double slash in '%s'", out);
    }

    /* 缓冲不足：不能写越界，且要报失败 */
    char small[4];
    memset(small, 'X', sizeof small);
    int r = join_path(small, sizeof small, "/ab", "cd");
    CHECK(r == 0, "cap too small should fail, r=%d", r);
    CHECK(small[0] == 'X' && small[1] == 'X' && small[2] == 'X' && small[3] == 'X',
          "failed join must not touch out");
}

/* 长度从 1 到 4096 每一档都检查：内容、长度、只有分隔符这一个斜杠 */
static void length_ladder(void) {
    static char dir[4098], name[4098], want[8200], out[8200];
    for (size_t L = 1; L <= 4096; L++) {
        /* 四种边界组合 */
        for (int trailing = 0; trailing <= 1; trailing++) {
            for (int leading = 0; leading <= 1; leading++) {
                /* 每一轮都从头构造，避免上一轮残留的结尾符干扰 */
                memset(dir, 'd', L);
                dir[L] = trailing ? '/' : '\0';
                dir[L + 1] = '\0';

                memset(name, 'n', L);
                name[L] = '\0';
                if (leading) {
                    memmove(name + 1, name, L + 1);
                    name[0] = '/';
                }

                /* 期望：目录主体 + 一个斜杠 + 文件名主体 */
                size_t want_len = L + 1 + L;
                memcpy(want, dir, L);
                want[L] = '/';
                memcpy(want + L + 1, name + leading, L);
                want[want_len] = '\0';

                int r = join_path(out, sizeof out, dir, name);
                CHECK(r == 1, "ladder L=%zu trailing=%d leading=%d r=%d", L, trailing, leading, r);
                CHECK(strlen(out) == want_len,
                      "ladder L=%zu len=%zu want=%zu", L, strlen(out), want_len);
                CHECK(strcmp(out, want) == 0,
                      "ladder L=%zu trailing=%d leading=%d content", L, trailing, leading);
                CHECK(count_slash(out) == 1,
                      "ladder L=%zu trailing=%d leading=%d slashes=%zu",
                      L, trailing, leading, count_slash(out));
            }
        }
    }
}

/* 一百万对随机路径，每一对只出一个斜杠且内容正确 */
static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
static uint32_t rnd(uint32_t bound) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (uint32_t)(rng_state % bound);
}

static void random_pairs(void) {
    static char dir[70], name[70], want[145], out[145];
    for (int it = 0; it < 1000000; it++) {
        size_t dl = 1 + rnd(64);
        size_t nl = 1 + rnd(64);
        for (size_t i = 0; i < dl; i++) dir[i] = (char)('a' + rnd(26));
        dir[dl] = '\0';
        for (size_t i = 0; i < nl; i++) name[i] = (char)('a' + rnd(26));
        name[nl] = '\0';

        int trailing = (int)rnd(2);
        int leading = (int)rnd(2);
        if (trailing) { dir[dl] = '/'; dir[dl + 1] = '\0'; }
        if (leading) {
            memmove(name + 1, name, nl + 1);
            name[0] = '/';
        }

        memcpy(want, dir, dl);
        want[dl] = '/';
        memcpy(want + dl + 1, name + leading, nl);
        want[dl + nl + 1] = '\0';

        int r = join_path(out, sizeof out, dir, name);
        CHECK(r == 1, "random it=%d r=%d", it, r);
        CHECK(strlen(out) == dl + nl + 1,
              "random it=%d len=%zu want=%zu", it, strlen(out), dl + nl + 1);
        CHECK(strcmp(out, want) == 0, "random it=%d content", it);
        CHECK(count_slash(out) == 1, "random it=%d slashes=%zu", it, count_slash(out));
        if (failures > 20) return;   /* 失败太多就不再刷屏 */
    }
}

/* 单次拼接耗时 */
static void timing(void) {
    static char out[64];
    static volatile int sink;
    const char *dir = "/var/lib/some_directory_name/";
    const char *name = "/a_file_name.log";
    const long iters = 1000000;

    double best = 1e9;
    for (int rep = 0; rep < 5; rep++) {
        struct timespec t0, t1;
        int acc = 0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (long i = 0; i < iters; i++) {
            join_path(out, sizeof out, dir, name);
            acc += (unsigned char)out[0];   /* 读结果，调用不会被当成无用代码删掉 */
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        sink += acc;
        double ns = ((double)(t1.tv_sec - t0.tv_sec) * 1e9 +
                     (double)(t1.tv_nsec - t0.tv_nsec)) / (double)iters;
        if (ns < best) best = ns;
    }
    printf("pathjoin: time=%.1f ns/op (limit 40)\n", best);
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    printf("pathjoin: timing not asserted under sanitizers\n");
#else
    CHECK(best <= 40.0, "join is %.1f ns/op, over 40", best);
#endif
}

int main(void) {
    setbuf(stdout, NULL);

    fixed_cases();
    length_ladder();
    random_pairs();
    timing();

    if (failures == 0) {
        char out[128];
        int r = join_path(out, sizeof out, "/var/lib/some_really_long_directory_name/",
                          "/a_really_long_file_name.log");
        printf("pathjoin: all checks passed, r=%d sample out='%s'\n", r, out);
    }
    printf("pathjoin: failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
