/* 运维采样进程：把进程级描述符指标通过 HTTP 暴露给采集器。
 *
 * 只在回环地址监听；生产环境由 systemd/进程管理器启动。
 * 采样值直接来自 fdlife_live() / fdlife_capacity()，即生命周期池的真实占用，
 * 不读 /proc，避免把本进程打开日志/套接字等描述符混进业务指标。
 *
 * 说明：本仓库验收环境对回环入站连接有限制，端到端验证改用同进程 socketpair
 * 自测（tools/ops_selftest），不依赖网络命名空间。
 */
#include "fd_ops_api.h"
#include "fdlife.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

int main(int argc, char **argv) {
    int port = 8099;
    if (argc > 1) port = atoi(argv[1]);

    fdlife_init();

    /* 快照模式：输出一次与 /api/fd 相同的 JSON 后退出。
     * 采集器在 HTTP 不可达时用它兜底，也是 CI 里可离线跑通的路径。 */
    if (argc > 1 && strcmp(argv[1], "--snapshot") == 0) {
        printf("{\"live\":%u,\"capacity\":%u,\"open_failures\":%lu}\n",
               fdlife_live(), fdlife_capacity(), fdlife_open_failures());
        return 0;
    }

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) { perror("socket"); return 1; }
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((unsigned short)port);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        perror("bind");
        return 1;
    }
    if (listen(listen_fd, 16) != 0) { perror("listen"); return 1; }
    fprintf(stderr, "fd_opsd: listening on 127.0.0.1:%d\n", port);

    for (;;) {
        int c = accept(listen_fd, 0, 0);
        if (c < 0) {
            if (errno == EINTR) continue;
            break;
        }
        fd_ops_handle_http(c);
        close(c);
    }
    close(listen_fd);
    return 0;
}
