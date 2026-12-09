#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "endian.h"

int main(void) {
    setbuf(stdout, NULL);
    uint8_t buf[4];

    /* 协议表基准值：0x01020304 -> 01 02 03 04，任何字节序的机器都必须如此 */
    put_be32(buf, 0x01020304u);
    static const uint8_t expect[4] = {0x01, 0x02, 0x03, 0x04};
    if (memcmp(buf, expect, 4) != 0) {
        printf("endian: FAIL bytes=%02x %02x %02x %02x (want 01 02 03 04)\n",
               buf[0], buf[1], buf[2], buf[3]);
        return 1;
    }
    uint32_t back = get_be32(buf);
    if (back != 0x01020304u) {
        printf("endian: FAIL readback=0x%08x (want 0x01020304)\n", back);
        return 1;
    }
    printf("endian: bytes=%02x %02x %02x %02x readback=0x%08x OK\n",
           buf[0], buf[1], buf[2], buf[3], back);

    /* 边界值往返 */
    const uint32_t edge[] = {0u, 0xffffffffu, 0x80000000u, 0x000000ffu,
                             0xff000000u, 0x0000ffffu, 0x12345678u};
    for (size_t i = 0; i < sizeof(edge) / sizeof(edge[0]); i++) {
        put_be32(buf, edge[i]);
        if (get_be32(buf) != edge[i]) {
            printf("endian: FAIL roundtrip 0x%08x\n", edge[i]);
            return 1;
        }
    }
    printf("endian: edge roundtrips OK\n");
    return 0;
}
