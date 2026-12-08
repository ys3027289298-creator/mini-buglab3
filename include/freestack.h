#include <stddef.h>
/* 生成一个缓冲并返回，由调用方释放。 */
char *make_temp(int n);
/* 释放 */
void drop_temp(char *p);
