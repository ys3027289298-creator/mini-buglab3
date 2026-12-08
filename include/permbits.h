#include <stddef.h>
/* 创建一个只允许属主读写的文件。 */
int make_private(const char *path);
/* 创建一个所有人可读、只有属主可写的文件 */
int make_public(const char *path);
