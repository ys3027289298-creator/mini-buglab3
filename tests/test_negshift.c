#include <stdio.h>
#include <stdint.h>
#include "negshift.h"

int main(void) {
    setbuf(stdout, NULL);
    printf("negshift: (100,2)=%u\n", to_fixed(100, 2));
    printf("negshift: (-100,2)=%u\n", to_fixed(-100, 2));
    /* 移位数等于宽度 */
    printf("negshift: (100,32)=%u\n", to_fixed(100, 32));
    printf("negshift: from(1,32)=%d\n", from_fixed(1, 32));
    return 0;
}
