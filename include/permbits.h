#ifndef PERMBITS_H
#define PERMBITS_H

/*
 * 权限位 —— 与 POSIX 属主 rwx 三位一一对应：
 *
 *      bit 2  1  0
 *          r  w  x
 *
 * 取值只有 0..7 八种组合。写权限唯一由 bit 1（PERM_WRITE）决定：
 *
 *      bits = 0  (---)  写拒绝
 *      bits = 2  (-w-)  写成功
 *      bits = 4  (r--)  写拒绝（只读）
 *      bits = 6  (rw-)  写成功（只读 + 可写都设上）
 *
 * 判定函数是 static inline 的纯位测试，热路径只有一次无符号与比较，
 * 不包含任何系统调用，也不依赖文件是否已经打开。
 *
 * 旧实现把十进制字面量当成八进制用（0600 写成 1100、0644 写成 644），
 * 又在判定里看了读位而不是写位，于是"设了只读照样能写、设了可写反而
 * 写不了"。本头文件给出唯一正确的位语义与磁盘 mode 映射。
 */

#include <stddef.h>
#include <stdatomic.h>

#define PERM_EXEC   0x1u /* ---x */
#define PERM_WRITE  0x2u /* -w-- */
#define PERM_READ   0x4u /* r--- */
#define PERM_RWX    0x7u /* rwx- */

/* 单次判定的时间预算（纳秒）；验收按批处理测量并扣掉循环开销。 */
#define PERM_DECIDE_BUDGET_NS 5u

#define PERM_PATH_MAX 512u

/* bits 是否落在合法值域 0..7。越界必须报错，不能按掩码静默截断。 */
static inline int perm_valid(unsigned bits) {
    return bits <= PERM_RWX;
}

/* 写权限判定 —— 唯一权威实现，只认 PERM_WRITE 位。
 * 非法值一律拒绝（默认不可写），避免上层被越界值绕过。 */
static inline int perm_can_write(unsigned bits) {
    return perm_valid(bits) && (bits & PERM_WRITE) != 0u;
}

static inline int perm_can_read(unsigned bits) {
    return perm_valid(bits) && (bits & PERM_READ) != 0u;
}

static inline int perm_can_exec(unsigned bits) {
    return perm_valid(bits) && (bits & PERM_EXEC) != 0u;
}

/* 只读 = 不可写。与 perm_can_write 严格互补（合法值域内）。 */
static inline int perm_is_readonly(unsigned bits) {
    return !perm_can_write(bits);
}

/* 位 -> 磁盘 mode：只映射属主三位，组/其他不参与权限模型。
 * 结果 0..0700。调用前应先通过 perm_valid。 */
static inline unsigned perm_to_mode(unsigned bits) {
    return (bits & PERM_RWX) << 6;
}

/* 磁盘 mode -> 位：取属主三位。 */
static inline unsigned perm_from_mode(unsigned mode) {
    return (mode >> 6) & PERM_RWX;
}

/* 把位画成 "rwx"/"-w-"/"--x"/"---" 形式（out 至少 4 字节）。 */
const char *perm_rwx_string(unsigned bits, char out[4]);

/* 旧接口：属主读写 0600 / 所有人可读、属主可写 0644。
 * mode 不受进程 umask 影响（先建后 fchmod 精确落位）。 */
int make_private(const char *path);
int make_public(const char *path);

/* 在真实路径上落权限位（chmod 精确 mode）；bits 越界返回 -1/EINVAL。 */
int perm_apply_path(const char *path, unsigned bits);

/* 读取真实路径的属主权限位（stat）。失败返回 -1。 */
int perm_read_path(const char *path, unsigned *bits_out);

/* 创建/截断文件并落到指定权限位。越界返回 -1/EINVAL。 */
int perm_create_path(const char *path, unsigned bits);

/*
 * 权限门 —— 一次打开、持续持有描述符；权限改动 fchmod 到 inode 并原子
 * 更新内存位，下一次写判定立刻使用新值，调用方不需要重开文件。
 *
 * 典型场景：文件在"可写"状态下打开句柄后改成"只读"，内核不会回收已开
 * 描述符的写能力（权限只在 open 时检查），因此必须由门在每次写之前按
 * 内存中的最新权限位做应用层裁决。perm_gate_write 用的就是同一个 fd，
 * 路径被删除也照样工作。
 */
typedef struct perm_gate {
    int             fd;                          /* 常开描述符，只打开一次 */
    _Atomic unsigned bits;                       /* 最新权限位，原子发布 */
    void           *lock;                        /* 串行化 fchmod 与写 */
    char            path[PERM_PATH_MAX];
} perm_gate_t;

/* 打开/创建文件并落到 bits。失败返回 -1。 */
int perm_gate_init(perm_gate_t *g, const char *path, unsigned bits);

/* 改权限：先 fchmod(fd) 落盘，再原子发布新位；两次调用之间判定看到旧值
 * 或新值，不会看到半更新。越界/失败返回 -1。 */
int perm_gate_set(perm_gate_t *g, unsigned bits);

/* 读取当前权限位（原子 acquire）。 */
unsigned perm_gate_bits(const perm_gate_t *g);

/* 常开描述符（验收用来证明"没有重开文件"）。 */
int perm_gate_fd(const perm_gate_t *g);

/* 按最新权限位写入：不可写返回 -1/EACCES；否则返回写入字节数。
 * fd 以 O_APPEND 打开，多次写入追加到文件末尾。 */
long perm_gate_write(perm_gate_t *g, const void *buf, size_t n);

/* 关闭并复位；返回 0。 */
int perm_gate_close(perm_gate_t *g);

#endif /* PERMBITS_H */
