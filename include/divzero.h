#include <stddef.h>
/* 按总数和份数算每份多少，份数为 0 时返回 0。 */
long per_share(long total, int parts);
/* 算百分比，总量为 0 时返回 0 */
int percent(long part, long total);
