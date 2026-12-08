#include <stddef.h>
#include <stdint.h>
/* 把 x 缩放到 [0, 1) 的定点数，返回 16 位结果。 */
uint16_t to_fixed(int x, int scale_bits);
/* 把定点数还原 */
int from_fixed(uint16_t v, int scale_bits);
