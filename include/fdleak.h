#include "fdlife.h"

#include <stddef.h>

/* 打开一个文件，读前 n 字节到缓冲，返回读到的字节数，失败返回 -1。 */
long read_head(const char *path, char *buf, size_t n);

/*
 * 批读统计。
 * ok          完整读到的个数（read 返回值 >= 0 即算成功，与旧行为一致）
 * open_failed 打不开的个数
 * read_failed 打开了但读不了的个数
 */
typedef struct {
    int ok;
    int open_failed;
    int read_failed;
} read_many_stats_t;

/*
 * 批量读若干文件。
 * 返回 0：全部成功；返回 1：存在失败（打不开与读不了分别记在 stats 里）；
 * 返回 -1：参数无效（paths 为空且 count 大于 0，或 count 为负）。
 * stats 可以为空，为空时仍完成读取，只是不回报计数。
 */
int read_many(const char **paths, int count, char *buf, size_t n,
              read_many_stats_t *stats);
