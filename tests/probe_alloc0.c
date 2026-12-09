/*
 * probe_alloc0.c —— alloc0 的黑盒单操作探针，供 server/e2e_check.py
 * 通过子进程调用，端到端验证“零字节写必失败”。
 *
 * 用法: probe_alloc0 <n> <elem> [write_bytes]
 *   分配 alloc_n(n, elem)，打印指针/分类/可用容量；若 write_bytes>0，
 *   用 memset 写 write_bytes 字节（零尺寸时必触发页故障，进程被信号
 *   杀死，不会打印 WRITE_OK），然后释放并打印 FREE_OK。
 *
 * 退出码：0 = 写与释放都成功；非 0 / 被信号杀死 = 写失败或其他错误。
 */
#define _GNU_SOURCE
#include "alloc0.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <n> <elem> [write_bytes]\n", argv[0]);
        return 2;
    }
    unsigned n = (unsigned)strtoul(argv[1], NULL, 10);
    unsigned elem = (unsigned)strtoul(argv[2], NULL, 10);
    long write_bytes = (argc >= 4) ? strtol(argv[3], NULL, 10) : 1L;

    void *p = alloc_n(n, elem);
    printf("ptr=%p sentinel=%d usable=%zu alloc_count=%llu\n",
           p, alloc0_is_zero_sentinel(p), alloc0_usable_size(p),
           alloc0_alloc_count());
    fflush(stdout);

    if (write_bytes > 0) {
        /* 注意：零尺寸返回只读保护区，这里的写会触发 SIGSEGV。 */
        memset(p, 0x5A, (size_t)write_bytes);
        printf("WRITE_OK bytes=%ld\n", write_bytes);
        fflush(stdout);
    }

    free_n(p);
    printf("FREE_OK\n");
    return 0;
}
