#include "charsign.h"

int table_lookup(const int *table, char byte) {
    /* 接口保持 char 不变，查表前就地把下标转成无符号：
     * byte 为负（原字节值 128..255）时映射到表的高位 128..255 项 */
    return table[(unsigned char)byte];
}
