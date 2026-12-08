#include "dupclose.h"

#include <fcntl.h>
#include <unistd.h>

int redirect_stdout(const char *path) {
    int saved = dup(STDOUT_FILENO);
    if (saved < 0) return -1;
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) return saved;      /* 打开失败，但没有关掉 saved 之后的路径 */
    dup2(fd, STDOUT_FILENO);
    /* 没有关掉 fd，也没在失败路径上处理 */
    close(fd);
    return saved;
}

void restore_stdout(int saved) {
    if (saved < 0) return;
    dup2(saved, STDOUT_FILENO);
    /* 没有 close(saved)，每调一次就漏一个描述符 */
}
