#include <stdio.h>
#include <stdint.h>
#include "bitfield.h"

int main(void) {
    setbuf(stdout, NULL);

    /* 1) 正常拼装 + 拆解：协议约定 ver 在高半字节、type 在低半字节 */
    uint8_t b = 0xAA;
    hdr8_status_t ps = hdr8_pack(3, 9, &b);
    unsigned v = 0, t = 0;
    hdr8_status_t us = hdr8_unpack(b, &v, &t);
    printf("bitfield: pack(3,9) status=%d packed=0x%02x; "
           "unpack status=%d ver=%u type=%u (expect 0x39, ver=3 type=9)\n",
           ps, b, us, v, t);

    /* 2) 全值域两端：0/0 与 15/15 */
    uint8_t b0 = 0, b15 = 0;
    hdr8_pack(0, 0, &b0);
    hdr8_pack(15, 15, &b15);
    unsigned v15 = 0, t15 = 0;
    hdr8_unpack(b15, &v15, &t15);
    printf("bitfield: pack(0,0)=0x%02x pack(15,15)=0x%02x "
           "unpack(0x%02x)->ver=%u type=%u (expect 0xFF, 15,15)\n",
           b0, b15, b15, v15, t15);

    /* 3) 超宽值必须被拒绝，且输出字节保持调用前的哨兵值（不溢出相邻字段） */
    uint8_t bad = 0x5A;
    hdr8_status_t rs = hdr8_pack(16, 0, &bad);
    printf("bitfield: pack(16,0) status=%d (expect %d=HDR8_ERR_RANGE), "
           "out=0x%02x (must remain 0x5a)\n", rs, HDR8_ERR_RANGE, bad);

    uint8_t bad2 = 0xA5;
    hdr8_status_t rs2 = hdr8_pack(0, 256, &bad2);
    printf("bitfield: pack(0,256) status=%d (expect %d=HDR8_ERR_RANGE), "
           "out=0x%02x (must remain 0xa5)\n", rs2, HDR8_ERR_RANGE, bad2);

    /* 4) 空指针参数 */
    printf("bitfield: pack(NULL out) status=%d (expect %d=HDR8_ERR_ARG)\n",
           hdr8_pack(1, 2, NULL), HDR8_ERR_ARG);

    return 0;
}
