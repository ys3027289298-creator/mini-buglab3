#include <stdio.h>
#include <stdint.h>
#include "castsigned.h"

int main(void) {
    setbuf(stdout, NULL);
    printf("castsigned: to_signed(100)=%d\n", to_signed(100));
    printf("castsigned: to_signed(0x80000000)=%d\n", to_signed(0x80000000u));
    printf("castsigned: overflow(UINT32_MAX,1)=%d\n", add_overflow(0xFFFFFFFFu, 1u));
    /* 转成有符号之后参与比较 */
    int32_t s = to_signed(0x80000000u);
    printf("castsigned: s > 0 ? %d\n", s > 0);
    return 0;
}
