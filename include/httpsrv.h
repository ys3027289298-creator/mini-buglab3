#ifndef HTTPSRV_H
#define HTTPSRV_H

#include <pthread.h>
#include "cfgchange.h"

/*
 * 极简 HTTP/1.1 服务（POSIX sockets，每连接一线程）。
 * 路由：
 *   GET  /                     -> web_dir/index.html（前端控制台）
 *   GET  /api/health           -> {"ok":true}
 *   GET  /api/config           -> 当前 net/store 配置（来自 SQLite）
 *   POST /api/changes          -> 前端按接口提交变更（JSON），走 cfg_change_submit
 *   GET  /api/changes          -> 存储变更日志记录（change.log）
 *
 * 这是“前端按接口提交”的服务端一半；server/cfgserver.c 是可执行入口，
 * tests/test_cfgapi.c 在进程内拉起它做端到端断言。
 */

typedef struct httpsrv {
    int listen_fd;
    int port;
    _Atomic int stop; /* 跨线程停止标志：原子读写，避免与 accept 轮询竞争 */
    pthread_t accept_th;
    int accept_started;
    cfg_system_t *sys;
    char web_dir[512];
    pthread_mutex_t conn_mu;
    pthread_cond_t conn_cv;
    int active_conns;
} httpsrv_t;

/* host 如 "127.0.0.1"；port 传 0 由内核分配（实际端口见 srv->port）。 */
int httpsrv_start(httpsrv_t *srv, cfg_system_t *sys, const char *web_dir,
                  const char *host, int port);

/* 停止接受新连接并等待在途连接结束（最多数秒），join 接受线程。 */
void httpsrv_stop(httpsrv_t *srv);

#endif /* HTTPSRV_H */
