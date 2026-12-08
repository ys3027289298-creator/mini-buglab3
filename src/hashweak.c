#include "hashweak.h"

unsigned hash_key(const char *s, unsigned buckets) {
    /* 只用前两个字符，短键几乎全撞在一起 */
    unsigned h = 0;
    for (int i = 0; i < 2 && s[i]; i++) h = h * 31u + (unsigned char)s[i];
    return h % buckets;
}

unsigned max_bucket(const char **keys, int n, unsigned buckets) {
    unsigned cnt[64] = {0};
    if (buckets > 64) buckets = 64;
    for (int i = 0; i < n; i++) cnt[hash_key(keys[i], buckets)]++;
    unsigned m = 0;
    for (unsigned i = 0; i < buckets; i++) if (cnt[i] > m) m = cnt[i];
    return m;
}
