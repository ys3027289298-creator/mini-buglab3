#include <stddef.h>
/* 把目录和文件名拼成完整路径，中间恰好一个斜杠。
 * 目录结尾的斜杠和文件名开头的斜杠收拢成一个，不重复也不缺。
 * 成功返回 1；缓冲不足或参数为 NULL 返回 0，失败时不写 out。 */
int join_path(char *out, size_t cap, const char *dir, const char *name);
