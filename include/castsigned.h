#include <stddef.h>
#include <stdint.h>
/* 把无符号的计数转成有符号，供下游按有符号处理。 */
int32_t to_signed(uint32_t v);
/* 判断两个无符号数相加会不会溢出 */
int add_overflow(uint32_t a, uint32_t b);
