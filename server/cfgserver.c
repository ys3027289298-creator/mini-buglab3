/*
 * cfgserver —— 配置变更系统的 HTTP 服务入口。
 *
 * 装配：SQLite 配置库 + 存储变更日志 + 拆分层级锁的 cfg_change 核心
 *       + 极简 HTTP 接口 + web/index.html 前端控制台。
 *
 * 用法：
 *   cfgserver [--dir runtime/cfg] [--web web] [--host 127.0.0.1] [--port 18080]
 *
 * 前端按接口 POST /api/changes 提交；变更内容落数据库并从库读回执行；
 * 变更记录追加到 <dir>/change.log。SIGINT/SIGTERM 优雅停止。
 */
#include "cfgchange.h"
#include "httpsrv.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static const char *arg_value(int argc, char **argv, const char *key, const char *def) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], key) == 0 && i + 1 < argc) return argv[i + 1];
        size_t kl = strlen(key);
        if (strncmp(argv[i], key, kl) == 0 && argv[i][kl] == '=')
            return argv[i] + kl + 1;
    }
    return def;
}

int main(int argc, char **argv) {
    const char *dir = arg_value(argc, argv, "--dir", "runtime/cfg");
    const char *web = arg_value(argc, argv, "--web", "web");
    const char *host = arg_value(argc, argv, "--host", "127.0.0.1");
    const char *port_s = arg_value(argc, argv, "--port", "18080");
    int port = atoi(port_s);
    if (port <= 0 || port > 65535) port = 18080;

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    cfg_system_t sys;
    if (cfg_system_open(&sys, dir) != 0) {
        fprintf(stderr, "cfgserver: failed to open system dir=%s\n", dir);
        return 1;
    }

    httpsrv_t srv;
    if (httpsrv_start(&srv, &sys, web, host, port) != 0) {
        fprintf(stderr, "cfgserver: failed to listen on %s:%d\n", host, port);
        cfg_system_close(&sys);
        return 1;
    }

    /* 就绪标记行供 tools/http_e2e.sh 等待。 */
    printf("LISTENING http://%s:%d dir=%s web=%s\n", host, srv.port, dir, web);
    fflush(stdout);

    while (!g_stop) pause();

    printf("cfgserver: stopping...\n");
    fflush(stdout);
    httpsrv_stop(&srv);
    cfg_system_close(&sys);
    printf("cfgserver: stopped\n");
    return 0;
}
