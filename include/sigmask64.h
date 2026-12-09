#include <stdint.h>

/* 服务端信号屏蔽掩码：编号 1..64 对应掩码的第 1..64 位（内部是 uint64 的位 0..63）。
 * 编号超出 1..64 时返回 -1，掩码保持不变；成功返回 0。
 * 掩码就是一个 uint64_t，两个掩码可直接做 & 和 |，结果与逐位运算一致。 */
int sm64_block(uint64_t *mask, int no);
int sm64_unblock(uint64_t *mask, int no);
/* 查询编号 no 是否被屏蔽；no 越界时返回 0。 */
int sm64_is_blocked(uint64_t mask, int no);
