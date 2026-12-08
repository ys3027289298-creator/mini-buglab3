#include <stddef.h>
/* 简单哈希：返回 0 到 buckets-1。 */
unsigned hash_key(const char *s, unsigned buckets);
/* 把一组键分到桶里，返回最大桶的大小。 */
unsigned max_bucket(const char **keys, int n, unsigned buckets);
