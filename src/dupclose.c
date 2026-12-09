#include "dupclose.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * 代际保护描述符表的实现。
 *
 * 不变量：
 *   1. 每个存活槽位 s->fd >= 0 且 s->gen 等于其当前句柄里的代际；
 *   2. 槽位回收后 s->fd == -1，再次分配时 s->gen 加一，旧句柄必然失配；
 *   3. 空闲栈里的槽位都满足 s->fd == -1；LIFO 使刚关闭的槽位最先被复用，
 *      与内核复用裸 fd 号码的时序同构，但代际让旧句柄无法再触碰新属主。
 */

struct fdt_slot {
    int      fd;     /* 真实 OS 描述符；-1 表示空槽 */
    uint32_t gen;    /* 当前占用代际：首次分配为 1，每次重新分配加 1 */
    char    *label;  /* 归属标记的自有拷贝，可为 NULL */
};

#define FDH_IDX_MASK 0xffffffffu

static fdh_t fdt_make_handle(unsigned idx1, uint32_t gen)
{
    return ((fdh_t)gen << 32) | (fdh_t)(uint32_t)idx1;
}

unsigned fdt_slot_index(fdh_t h)
{
    return (unsigned)(uint32_t)h;
}

unsigned fdt_generation(fdh_t h)
{
    return (unsigned)(uint32_t)(h >> 32);
}

int fdt_init(struct fdt_table *t, unsigned cap)
{
    if (t == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (cap == 0) {
        errno = EINVAL;
        return -1;
    }
    struct fdt_slot *slots = calloc(cap, sizeof(*slots));
    unsigned *stack = malloc((size_t)cap * sizeof(*stack));
    if (slots == NULL || stack == NULL) {
        free(slots);
        free(stack);
        errno = ENOMEM;
        return -1;
    }
    /* 初始化空闲栈：压入全部下标，弹栈顺序为 cap-1 .. 0。 */
    for (unsigned i = 0; i < cap; i++)
        stack[i] = i;

    t->slots = slots;
    t->free_stack = stack;
    t->free_top = cap;
    t->cap = cap;
    t->live = 0;
    t->opens_total = 0;
    t->closes_total = 0;
    return 0;
}

void fdt_fini(struct fdt_table *t)
{
    if (t == NULL)
        return;
    if (t->slots != NULL) {
        for (unsigned i = 0; i < t->cap; i++) {
            struct fdt_slot *s = &t->slots[i];
            if (s->fd >= 0)
                (void)close(s->fd);
            free(s->label);
        }
        free(t->slots);
    }
    free(t->free_stack);
    t->slots = NULL;
    t->free_stack = NULL;
    t->free_top = 0;
    t->cap = 0;
    t->live = 0;
}

struct fdt_table *fdt_create(unsigned cap)
{
    struct fdt_table *t = calloc(1, sizeof(*t));
    if (t == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    if (fdt_init(t, cap) != 0) {
        free(t);
        return NULL;
    }
    return t;
}

void fdt_destroy(struct fdt_table *t)
{
    if (t == NULL)
        return;
    fdt_fini(t);
    free(t);
}

unsigned fdt_capacity(const struct fdt_table *t)
{
    return t != NULL ? t->cap : 0;
}

unsigned fdt_live(const struct fdt_table *t)
{
    return t != NULL ? t->live : 0;
}

unsigned long fdt_opens(const struct fdt_table *t)
{
    return t != NULL ? t->opens_total : 0;
}

unsigned long fdt_closes(const struct fdt_table *t)
{
    return t != NULL ? t->closes_total : 0;
}

/* 校验句柄并返回槽位；失败时已设置 EBADF。 */
static struct fdt_slot *fdt_lookup(const struct fdt_table *t, fdh_t h,
                                  unsigned *idx1_out)
{
    unsigned idx1 = fdt_slot_index(h);
    uint32_t gen = (uint32_t)fdt_generation(h);

    if (t == NULL || t->slots == NULL || idx1 == 0 || idx1 > t->cap ||
        gen == 0) {
        errno = EBADF;
        return NULL;
    }
    struct fdt_slot *s = &t->slots[idx1 - 1];
    if (s->fd < 0 || s->gen != gen) {
        errno = EBADF;
        return NULL;
    }
    if (idx1_out != NULL)
        *idx1_out = idx1;
    return s;
}

int fdt_valid(const struct fdt_table *t, fdh_t h)
{
    return fdt_lookup(t, h, NULL) != NULL;
}

int fdt_raw(struct fdt_table *t, fdh_t h)
{
    struct fdt_slot *s = fdt_lookup(t, h, NULL);
    if (s == NULL)
        return -1;
    return s->fd;
}

/* 从空闲栈取一个槽位并推进代际；成功返回槽位下标（0 基）。 */
static int fdt_alloc_slot(struct fdt_table *t, struct fdt_slot **out)
{
    if (t->free_top == 0) {
        errno = EMFILE;
        return -1;
    }
    unsigned i = t->free_stack[--t->free_top];
    struct fdt_slot *s = &t->slots[i];
    /* 空闲槽位必须已回收；代际单调推进，使任何旧句柄失配。 */
    s->fd = -1;
    s->gen += 1;
    *out = s;
    return (int)i;
}

fdh_t fdt_open(struct fdt_table *t, const char *path, int flags,
               unsigned mode, const char *label)
{
    if (t == NULL || t->slots == NULL || path == NULL) {
        errno = EINVAL;
        return FDH_INVALID;
    }

    int raw = open(path, flags, mode);
    if (raw < 0)
        return FDH_INVALID;

    struct fdt_slot *s;
    int i = fdt_alloc_slot(t, &s);
    if (i < 0) {
        int saved_errno = errno;
        (void)close(raw);
        errno = saved_errno;
        return FDH_INVALID;
    }

    char *owned_label = NULL;
    if (label != NULL) {
        owned_label = strdup(label);
        if (owned_label == NULL) {
            int saved_errno = errno;
            (void)close(raw);
            /* 槽位尚未发出句柄：直接退回空闲栈，代际保持 alloc 时的推进值。 */
            s->fd = -1;
            t->free_stack[t->free_top++] = (unsigned)i;
            errno = saved_errno;
            return FDH_INVALID;
        }
    }

    s->fd = raw;
    s->label = owned_label;
    t->live += 1;
    t->opens_total += 1;
    return fdt_make_handle((unsigned)i + 1, s->gen);
}

fdh_t fdt_adopt(struct fdt_table *t, int rawfd, const char *label)
{
    if (t == NULL || t->slots == NULL || rawfd < 0) {
        errno = EINVAL;
        return FDH_INVALID;
    }

    struct fdt_slot *s;
    int i = fdt_alloc_slot(t, &s);
    if (i < 0) {
        int saved_errno = errno;
        (void)close(rawfd); /* 接管失败：不能让调用方漏关 */
        errno = saved_errno;
        return FDH_INVALID;
    }

    char *owned_label = NULL;
    if (label != NULL) {
        owned_label = strdup(label);
        if (owned_label == NULL) {
            int saved_errno = errno;
            (void)close(rawfd);
            s->fd = -1;
            t->free_stack[t->free_top++] = (unsigned)i;
            errno = saved_errno;
            return FDH_INVALID;
        }
    }

    s->fd = rawfd;
    s->label = owned_label;
    t->live += 1;
    t->opens_total += 1;
    return fdt_make_handle((unsigned)i + 1, s->gen);
}

int fdt_retire(struct fdt_table *t, fdh_t h, int *raw_out)
{
    unsigned idx1;
    struct fdt_slot *s = fdt_lookup(t, h, &idx1);
    if (s == NULL)
        return -1; /* errno 已由 fdt_lookup 置为 EBADF */

    int raw = s->fd;
    char *label = s->label;

    /* 先作废句柄并回收槽位，再由调用方释放底层描述符：
       这样即使随后的 close(2) 出错，旧句柄也已经永久失效，
       槽位可以立即被新打开的描述符安全复用。 */
    s->fd = -1;
    s->label = NULL;
    free(label);

    unsigned i = idx1 - 1;
    t->free_stack[t->free_top++] = i;
    t->live -= 1;
    t->closes_total += 1;

    if (raw_out != NULL)
        *raw_out = raw;
    return 0;
}

int fdt_close(struct fdt_table *t, fdh_t h)
{
    int raw = -1;
    if (fdt_retire(t, h, &raw) != 0)
        return -1;
    if (close(raw) != 0)
        return -1; /* 槽位已回收；errno 透传 close(2) 的结果 */
    return 0;
}

long fdt_read(struct fdt_table *t, fdh_t h, void *buf, size_t n)
{
    struct fdt_slot *s = fdt_lookup(t, h, NULL);
    if (s == NULL)
        return -1;
    return (long)read(s->fd, buf, n);
}

long fdt_write(struct fdt_table *t, fdh_t h, const void *buf, size_t n)
{
    struct fdt_slot *s = fdt_lookup(t, h, NULL);
    if (s == NULL)
        return -1;
    return (long)write(s->fd, buf, n);
}

off_t fdt_seek(struct fdt_table *t, fdh_t h, off_t offset, int whence)
{
    struct fdt_slot *s = fdt_lookup(t, h, NULL);
    if (s == NULL)
        return (off_t)-1;
    return lseek(s->fd, offset, whence);
}

long fdt_pread(struct fdt_table *t, fdh_t h, void *buf, size_t n, off_t offset)
{
    struct fdt_slot *s = fdt_lookup(t, h, NULL);
    if (s == NULL)
        return -1;
    return (long)pread(s->fd, buf, n, offset);
}

long fdt_pwrite(struct fdt_table *t, fdh_t h, const void *buf, size_t n,
                off_t offset)
{
    struct fdt_slot *s = fdt_lookup(t, h, NULL);
    if (s == NULL)
        return -1;
    return (long)pwrite(s->fd, buf, n, offset);
}
