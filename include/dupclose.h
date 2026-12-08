#include <stddef.h>
/* 把标准输出重定向到文件，返回原来的描述符。 */
int redirect_stdout(const char *path);
/* 恢复标准输出 */
void restore_stdout(int saved);
