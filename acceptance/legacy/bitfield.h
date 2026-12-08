#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t ver : 4;
    uint8_t type : 4;
} hdr8_t;

/* 把头部打包成一个字节 */
uint8_t hdr8_pack(unsigned ver, unsigned type);
/* 拆一个字节 */
void hdr8_unpack(uint8_t b, unsigned *ver, unsigned *type);
