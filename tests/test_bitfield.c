#include <stdio.h>
#include <stdint.h>
#include "bitfield.h"

int main(void) {
    setbuf(stdout, NULL);
    uint8_t b = hdr8_pack(3, 9);
    unsigned v = 0, t = 0;
    hdr8_unpack(b, &v, &t);
    printf("bitfield: packed=0x%02x ver=%u type=%u (expect 3, 9)\n", b, v, t);

    /* 再看结构体自己怎么排 */
    hdr8_t h;
    __builtin_memcpy(&h, &b, 1);
    printf("bitfield: struct ver=%u type=%u\n", (unsigned)h.ver, (unsigned)h.type);
    return 0;
}
