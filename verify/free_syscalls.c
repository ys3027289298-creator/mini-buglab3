/*
 * 无 libc 的交叉目标（s390x / i386）的系统调用桩：write 与 exit。
 * 只在 TD_FREESTANDING 构建里参与链接，不进入主库、不参与验收判定。
 */
#include <stdint.h>

long td_write(long fd, const char *s, long n);
void td_exit(int code);

#if defined(__s390x__)
/* s390x：write / exit 分别是 svc 4 / svc 1，参数在通用寄存器 */
static long td_svc1(long nr, long a) {
    register long r1 __asm__("1") = nr;
    register long r2 __asm__("2") = a;
    __asm__ volatile("svc 0" : "+r"(r2) : "r"(r1) : "memory");
    return r2;
}
static long td_svc3(long nr, long a, long b, long c) {
    register long r1 __asm__("1") = nr;
    register long r2 __asm__("2") = a;
    register long r3 __asm__("3") = b;
    register long r4 __asm__("4") = c;
    __asm__ volatile("svc 0" : "+r"(r2) : "r"(r1), "r"(r3), "r"(r4) : "memory");
    return r2;
}
long td_write(long fd, const char *s, long n) {
    long done = 0;
    while (done < n) {
        long w = td_svc3(4 /* write */, fd, (long)(s + done), n - done);
        if (w <= 0) break;
        done += w;
    }
    return done;
}
void td_exit(int code) { td_svc1(1 /* exit */, code); __builtin_unreachable(); }

#elif defined(__i386__)
/* i386：int 0x80，write=4 / exit=1，参数走 ebx/ecx/edx */
long td_write(long fd, const char *s, long n) {
    long done = 0;
    while (done < n) {
        long r;
        __asm__ volatile("int $0x80" : "=a"(r)
                         : "a"(4L), "b"(fd), "c"(s + done), "d"(n - done)
                         : "memory");
        if (r <= 0) break;
        done += r;
    }
    return done;
}
void td_exit(int code) {
    __asm__ volatile("int $0x80" : : "a"(1L), "b"((long)code) : "memory");
    __builtin_unreachable();
}

#else
#error "TD_FREESTANDING 目前只实现了 s390x 与 i386 两个目标"
#endif
