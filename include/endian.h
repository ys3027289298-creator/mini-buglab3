#include <stddef.h>
#include <stdint.h>
/* 把 32 位整数写成网络序（大端）到四字节。 */
void put_be32(uint8_t *out, uint32_t v);
/* 从四字节读回 */
uint32_t get_be32(const uint8_t *in);
