#ifndef FD_OPS_API_H
#define FD_OPS_API_H

/*
 * 运维接口的请求处理，与监听/套接字解耦，便于在同一进程内用 socketpair 自测。
 *
 *   GET /api/fd      -> {"live":N,"capacity":192,"open_failures":K}
 *   GET /api/health  -> {"ok":true}
 * 其余路径返回 404。
 */
void fd_ops_handle_http(int fd);

#endif
