#include "fdlife.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

/*
 * 句柄是池里的序号（1 起），0 表示无效。
 * 槽位直接存 fd 与属主；属主是常量字符串，不复制，不携带所有权。
 * 池满即拒绝打开，这是硬上限，不随请求增长。
 */
typedef struct {
    int fd;                /* -1 表示空槽 */
    fdh_t next_free;       /* 空闲链，0 表示链尾 */
    const char *owner;     /* 归属追踪，仅做诊断 */
} slot_t;

static slot_t g_slots[FDLIFE_CAP];
static fdh_t g_free_head;
static unsigned g_live;
static unsigned long g_open_failures;
static int g_ready;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

/* 在持锁状态下调用：建立空闲链。 */
static void init_locked(void) {
    g_live = 0;
    g_free_head = 0;
    for (fdh_t h = FDLIFE_CAP; h >= 1; h--) {
        g_slots[h - 1].fd = -1;
        g_slots[h - 1].owner = 0;
        g_slots[h - 1].next_free = g_free_head;
        g_free_head = h;
    }
    g_ready = 1;
}

static void release_locked(fdh_t h) {
    if (h == FDH_INVALID || h > FDLIFE_CAP) return;
    slot_t *s = &g_slots[h - 1];
    if (s->fd < 0) return;
    s->fd = -1;
    s->owner = 0;
    s->next_free = g_free_head;
    g_free_head = h;
    g_live--;
}

void fdlife_init(void) {
    pthread_mutex_lock(&g_lock);
    /* 重复初始化：先把还活着的句柄统一回收 */
    if (g_ready) {
        for (fdh_t h = 1; h <= FDLIFE_CAP; h++) {
            if (g_slots[h - 1].fd >= 0) close(g_slots[h - 1].fd);
        }
    }
    g_open_failures = 0;
    init_locked();
    pthread_mutex_unlock(&g_lock);
}

void fdlife_shutdown(void) {
    fdlife_init();
}

unsigned fdlife_live(void) {
    pthread_mutex_lock(&g_lock);
    unsigned n = g_live;
    pthread_mutex_unlock(&g_lock);
    return n;
}

unsigned fdlife_capacity(void) { return FDLIFE_CAP; }

unsigned long fdlife_open_failures(void) {
    pthread_mutex_lock(&g_lock);
    unsigned long n = g_open_failures;
    pthread_mutex_unlock(&g_lock);
    return n;
}

static fdh_t adopt_locked(int fd, const char *owner) {
    if (fd < 0) return FDH_INVALID;
    if (!g_ready) init_locked();
    if (g_free_head == 0) {
        /* 池满：调用方仍然拥有 fd，由调用方处理 */
        return FDH_INVALID;
    }
    fdh_t h = g_free_head;
    slot_t *s = &g_slots[h - 1];
    g_free_head = s->next_free;
    s->fd = fd;
    s->owner = owner;
    s->next_free = 0;
    g_live++;
    return h;
}

fdh_t fdlife_open_mk(const char *path, int flags, unsigned mode, const char *owner) {
    if (!path) return FDH_INVALID;
    int fd = open(path, flags, (flags & O_CREAT) ? (mode_t)mode : 0);
    if (fd < 0) {
        pthread_mutex_lock(&g_lock);
        g_open_failures++;
        pthread_mutex_unlock(&g_lock);
        return FDH_INVALID;
    }
    pthread_mutex_lock(&g_lock);
    if (!g_ready) init_locked();
    fdh_t h = adopt_locked(fd, owner);
    pthread_mutex_unlock(&g_lock);
    if (h == FDH_INVALID) {
        /* 池满，本次打开失败，描述符必须当场关闭 */
        close(fd);
        pthread_mutex_lock(&g_lock);
        g_open_failures++;
        pthread_mutex_unlock(&g_lock);
    }
    return h;
}

fdh_t fdlife_open_ro(const char *path, const char *owner) {
    return fdlife_open_mk(path, O_RDONLY, 0, owner);
}

fdh_t fdlife_open_rw(const char *path, const char *owner) {
    return fdlife_open_mk(path, O_CREAT | O_WRONLY | O_TRUNC, 0600, owner);
}

fdh_t fdlife_dup(int fd, const char *owner) {
    if (fd < 0) return FDH_INVALID;
    int copy = dup(fd);
    if (copy < 0) {
        pthread_mutex_lock(&g_lock);
        g_open_failures++;
        pthread_mutex_unlock(&g_lock);
        return FDH_INVALID;
    }
    pthread_mutex_lock(&g_lock);
    fdh_t h = adopt_locked(copy, owner);
    pthread_mutex_unlock(&g_lock);
    if (h == FDH_INVALID) {
        close(copy);
        pthread_mutex_lock(&g_lock);
        g_open_failures++;
        pthread_mutex_unlock(&g_lock);
    }
    return h;
}

int fdlife_close(fdh_t h) {
    if (h == FDH_INVALID || h > FDLIFE_CAP) return -1;
    pthread_mutex_lock(&g_lock);
    if (!g_ready) {
        pthread_mutex_unlock(&g_lock);
        return -1;
    }
    slot_t *s = &g_slots[h - 1];
    int fd = s->fd;
    if (fd < 0) {
        pthread_mutex_unlock(&g_lock);
        return -1;
    }
    release_locked(h);
    pthread_mutex_unlock(&g_lock);
    return close(fd) == 0 ? 0 : -1;
}

long fdlife_read(fdh_t h, void *buf, size_t n) {
    int fd = fdlife_raw(h);
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    return (long)read(fd, buf, n);
}

int fdlife_raw(fdh_t h) {
    if (h == FDH_INVALID || h > FDLIFE_CAP) return -1;
    pthread_mutex_lock(&g_lock);
    if (!g_ready) {
        pthread_mutex_unlock(&g_lock);
        return -1;
    }
    int fd = g_slots[h - 1].fd;
    pthread_mutex_unlock(&g_lock);
    return fd;
}

int fdlife_valid(fdh_t h) {
    return fdlife_raw(h) >= 0;
}
