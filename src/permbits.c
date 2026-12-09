#define _POSIX_C_SOURCE 200809L

#include "permbits.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const char *perm_rwx_string(unsigned bits, char out[4]) {
    if (!perm_valid(bits)) {
        out[0] = '?';
        out[1] = '?';
        out[2] = '?';
        out[3] = '\0';
        return out;
    }
    out[0] = (bits & PERM_READ) ? 'r' : '-';
    out[1] = (bits & PERM_WRITE) ? 'w' : '-';
    out[2] = (bits & PERM_EXEC) ? 'x' : '-';
    out[3] = '\0';
    return out;
}

/* 建/截断后立刻 fchmod，使结果不受 umask 影响。 */
static int create_with_bits(const char *path, unsigned bits) {
    if (!perm_valid(bits)) { errno = EINVAL; return -1; }
    if (!path || !*path) { errno = EINVAL; return -1; }
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC,
                  (mode_t)perm_to_mode(bits));
    if (fd < 0) return -1;
    /* open(2) 的 mode 会被进程 umask 削减，fchmod 才能精确落位。 */
    if (fchmod(fd, (mode_t)perm_to_mode(bits)) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    close(fd);
    return 0;
}

int make_private(const char *path) {
    /* 0600：属主读写 */
    return create_with_bits(path, PERM_READ | PERM_WRITE) == 0;
}

int make_public(const char *path) {
    /* 0644：所有人可读、属主可写（本模型只跟踪属主三位 => rw） */
    if (!path || !*path) { errno = EINVAL; return 0; }
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    if (fchmod(fd, 0644) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return 0;
    }
    close(fd);
    return 1;
}

int perm_create_path(const char *path, unsigned bits) {
    return create_with_bits(path, bits);
}

int perm_apply_path(const char *path, unsigned bits) {
    if (!perm_valid(bits)) { errno = EINVAL; return -1; }
    if (!path || !*path) { errno = EINVAL; return -1; }
    if (chmod(path, (mode_t)perm_to_mode(bits)) != 0) return -1;
    return 0;
}

int perm_read_path(const char *path, unsigned *bits_out) {
    if (!path || !bits_out) { errno = EINVAL; return -1; }
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    *bits_out = perm_from_mode((unsigned)st.st_mode);
    return 0;
}

/* ---------------- 权限门 ---------------- */

/* 常开时刻意用 O_RDWR 打开：权限门要能在同一个 fd 上从"可写"切到"只读"
 * 再切回来，而内核只在 open(2) 时刻检查权限，之后 fchmod 不会回收已开
 * 描述符的能力。真正的裁决在 perm_gate_write：每次写之前读内存里的权威
 * 权限位，位里没有 PERM_WRITE 就返回 EACCES，一次都不落到 write(2)。
 *
 * 若目标文件当前权限不允许属主打开（例如 bits=0/只读的既有文件），先把
 * 路径临时 chmod 成 0600 再打开；init 结束前 fchmod 回目标位，最终状态
 * 仍与请求一致。 */
static int open_gate_fd(const char *path) {
    int fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0 && errno == EACCES) {
        if (chmod(path, 0600) == 0)
            fd = open(path, O_RDWR | O_APPEND | O_CLOEXEC, 0600);
    }
    return fd;
}

int perm_gate_init(perm_gate_t *g, const char *path, unsigned bits) {
    /* 先把门置成安全态：即使下面失败，调用方照常 perm_gate_close 也不会
     * 碰到未初始化字段。 */
    if (g) {
        g->fd = -1;
        g->lock = NULL;
        atomic_init(&g->bits, 0u);
    }
    if (!g || !path || !*path || !perm_valid(bits)) { errno = EINVAL; return -1; }
    if (strlen(path) >= PERM_PATH_MAX) { errno = ENAMETOOLONG; return -1; }

    pthread_mutex_t *mu = calloc(1, sizeof(*mu));
    if (!mu) return -1;
    pthread_mutex_init(mu, NULL);

    int fd = open_gate_fd(path);
    if (fd < 0) {
        int saved = errno;
        pthread_mutex_destroy(mu);
        free(mu);
        errno = saved;
        return -1;
    }
    if (fchmod(fd, (mode_t)perm_to_mode(bits)) != 0) {
        int saved = errno;
        close(fd);
        pthread_mutex_destroy(mu);
        free(mu);
        errno = saved;
        return -1;
    }

    g->fd = fd;
    g->lock = mu;
    snprintf(g->path, sizeof(g->path), "%s", path);
    atomic_init(&g->bits, bits);
    return 0;
}

int perm_gate_set(perm_gate_t *g, unsigned bits) {
    if (!g || g->fd < 0 || !g->lock) { errno = EINVAL; return -1; }
    if (!perm_valid(bits)) { errno = EINVAL; return -1; }

    pthread_mutex_t *mu = g->lock;
    pthread_mutex_lock(mu);
    /* 同一个常开 fd 上 fchmod：不重开文件。新位在锁内发布，因此紧接的
     * 下一次 perm_gate_write 必然按新位裁决。 */
    if (fchmod(g->fd, (mode_t)perm_to_mode(bits)) != 0) {
        int saved = errno;
        pthread_mutex_unlock(mu);
        errno = saved;
        return -1;
    }
    atomic_store_explicit(&g->bits, bits, memory_order_release);
    pthread_mutex_unlock(mu);
    return 0;
}

unsigned perm_gate_bits(const perm_gate_t *g) {
    if (!g || g->fd < 0) return 0;
    return atomic_load_explicit(&g->bits, memory_order_acquire);
}

int perm_gate_fd(const perm_gate_t *g) {
    return g ? g->fd : -1;
}

long perm_gate_write(perm_gate_t *g, const void *buf, size_t n) {
    if (!g || g->fd < 0 || !g->lock) { errno = EINVAL; return -1; }
    if (!buf && n) { errno = EINVAL; return -1; }

    pthread_mutex_t *mu = g->lock;
    /* 判定与写入在同一临界区内完成：perm_gate_set 无法在两者之间插入，
     * 所以"改成只读之后的下一次写"必定被拒绝，而不会落进旧权限窗口。 */
    pthread_mutex_lock(mu);
    unsigned bits = atomic_load_explicit(&g->bits, memory_order_acquire);
    if (!perm_can_write(bits)) {
        pthread_mutex_unlock(mu);
        errno = EACCES;
        return -1;
    }
    if (n == 0) {
        pthread_mutex_unlock(mu);
        return 0;
    }
    ssize_t got = write(g->fd, buf, n);
    int saved = errno;
    pthread_mutex_unlock(mu);
    errno = saved;
    return (long)got;
}

int perm_gate_close(perm_gate_t *g) {
    if (!g) return -1;
    if (g->fd >= 0) close(g->fd);
    if (g->lock) {
        pthread_mutex_t *mu = g->lock;
        pthread_mutex_destroy(mu);
        free(mu);
    }
    g->fd = -1;
    g->lock = NULL;
    atomic_store_explicit(&g->bits, 0u, memory_order_release);
    return 0;
}
