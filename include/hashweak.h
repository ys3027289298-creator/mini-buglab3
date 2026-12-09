#ifndef HASHWEAK_H
#define HASHWEAK_H

#include <stddef.h>

/*
 * 开放寻址（线性探测）哈希表，键和值均为 NUL 结尾字符串。
 * 单线程使用；表内部持有键、值的私有副本。
 *
 * 正确性约定：
 *  - 哈希只决定探测起点，命中槽位后必须做完整键比较；
 *    因此哈希相同但键不同的条目永远不会互相串值。
 *  - htable_get 返回的指针指向表内 arena，在下次修改
 *    （put/del/clear）之前保持有效。
 */
typedef struct htable htable_t;

htable_t *htable_new(void);
void htable_free(htable_t *t);

/* 返回 1：新插入；0：键已存在、值被更新；-1：内存分配失败。 */
int htable_put(htable_t *t, const char *key, const char *value);

/* 键不存在时返回 NULL（空字符串键不允许）。 */
const char *htable_get(htable_t *t, const char *key);

/* 返回 1：确实删除了一条；0：键不存在。 */
int htable_del(htable_t *t, const char *key);

size_t htable_size(const htable_t *t);

/* 清空全部条目并释放键/值存储，表对象本身可继续使用。 */
void htable_clear(htable_t *t);

/* 表内部使用的 32 位哈希（FNV-1a，全键参与），供测试构造同哈希键对。 */
unsigned int htable_hash(const char *s);

/* 简单哈希：返回 0 到 buckets-1（buckets 为 0 时返回 0）。 */
unsigned hash_key(const char *s, unsigned buckets);

/* 把一组键分到桶里，返回最大桶的大小。 */
unsigned max_bucket(const char **keys, int n, unsigned buckets);

#endif
