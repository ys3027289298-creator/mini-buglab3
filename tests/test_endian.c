#include <stdio.h>
#include <stdint.h>
#include "endian.h"

int main(void) {
    setbuf(stdout, NULL);
    uint8_t buf[4];
    put_be32(buf, 0x01020304u);
    printf("endian: bytes=%02x %02x %02x %02x\n", buf[0], buf[1], buf[2], buf[3]);
    printf("endian: readback=0x%08x (expect 0x01020304)\n", get_be32(buf));
    return 0;
}
