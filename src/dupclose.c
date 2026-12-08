#include "dupclose.h"
#include "fdlife.h"

#include <fcntl.h>
#include <unistd.h>

int redirect_stdout(const char *path) {
    fdh_t saved = fdlife_dup(STDOUT_FILENO, "stdout-backup");
    if (saved == FDH_INVALID) return -1;
    fdh_t fd = fdlife_open_mk(path, O_CREAT | O_WRONLY | O_TRUNC, 0644, "stdout-redir");
    if (fd == FDH_INVALID) return (int)saved;   /* 打开失败，句柄返回给调用方接管 */
    if (dup2(fdlife_raw(fd), STDOUT_FILENO) < 0) {
        fdlife_close(fd);
        return (int)saved;
    }
    fdlife_close(fd);
    return (int)saved;
}

void restore_stdout(int saved) {
    if (saved == 0) return;
    if (dup2(fdlife_raw((fdh_t)saved), STDOUT_FILENO) < 0) return;
    /* 恢复之后由生命周期关闭备份句柄 */
    fdlife_close((fdh_t)saved);
}
