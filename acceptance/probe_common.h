/*
 * probe_common.h —— 跨平台验收探针共用的最小输出层。
 *
 * 探针以 -ffreestanding -nostdlib 构建，不依赖 libc：
 * 输出只走 raw write 系统调用，因此同一份探针源码可以分别为
 *   - x86_64 Linux（小端，gcc 原生）
 *   - s390x Linux（大端，clang 交叉编译 + qemu-user 运行）
 * 生成逐行可比的规范向量。探针只调用真实的 src/bitfield.c 编解码实现。
 */
#ifndef HDR8_PROBE_COMMON_H
#define HDR8_PROBE_COMMON_H

#include <stdint.h>

#if defined(__s390x__)
/* 由 probe_sys_s390x.S 提供：C ABI 参数 r2=fd r3=buf r4=len */
extern long hdr_sys_write(int fd, const void *buf, long len);
extern void hdr_sys_exit(int code);
#define PROBE_WRITE(fd, buf, len) hdr_sys_write((fd), (buf), (long)(len))
#define PROBE_EXIT(code)         hdr_sys_exit(code)
#elif defined(__x86_64__)
static long hdr_sys_write(int fd, const void *buf, long len) {
    long ret;
    __asm__ volatile ("syscall"
                      : "=a"(ret)
                      : "a"(1L), "D"((long)fd), "S"(buf), "d"(len)
                      : "rcx", "r11", "memory");
    return ret;
}
static void hdr_sys_exit(int code) {
    __asm__ volatile ("syscall"
                      : : "a"(60L), "D"((long)code)
                      : "rcx", "r11", "memory");
    __builtin_unreachable();
}
#define PROBE_WRITE(fd, buf, len) hdr_sys_write((fd), (buf), (long)(len))
#define PROBE_EXIT(code)         hdr_sys_exit(code)
#else
#error "probe_common.h: unsupported architecture"
#endif

static unsigned p_strlen(const char *s) {
    unsigned n = 0;
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

static void p_write_all(const char *s, unsigned n) {
    const char *p = s;
    long left = (long)n;
    while (left > 0) {
        long w = PROBE_WRITE(1, p, left);
        if (w <= 0) {
            PROBE_EXIT(2); /* 输出失败只能退出，避免死循环 */
        }
        p += w;
        left -= w;
    }
}

static void p_str(const char *s) {
    p_write_all(s, p_strlen(s));
}

static void p_char(char c) {
    p_write_all(&c, 1);
}

/* 十进制无符号整数（覆盖本探针所有取值） */
static void p_u(unsigned x) {
    char buf[16];
    unsigned n = 0;
    if (x == 0) {
        p_char('0');
        return;
    }
    while (x > 0) {
        buf[n++] = (char)('0' + (x % 10u));
        x /= 10u;
    }
    while (n > 0) {
        p_char(buf[--n]);
    }
}

/* 两位小写十六进制（不带 0x 前缀，由调用方决定） */
static void p_hex2(unsigned x) {
    static const char d[] = "0123456789abcdef";
    p_char(d[(x >> 4) & 0xFu]);
    p_char(d[x & 0xFu]);
}

static void p_nl(void) {
    p_char('\n');
}

#endif /* HDR8_PROBE_COMMON_H */
