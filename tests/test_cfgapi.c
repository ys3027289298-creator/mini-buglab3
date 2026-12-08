#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#include "cfgchange.h"
#include "httpsrv.h"

/* 进程内拉起 HTTP 服务，用裸 socket 走一遍“前端按接口提交”的完整链路：
 * GET / 前端页面、GET /api/config、POST /api/changes（含混合）、GET /api/changes。 */

static int g_checks = 0, g_failures = 0;
#define CHECK(cond, name) do { g_checks++; if (cond) printf("  ok   %s\n", name); \
    else { g_failures++; printf("  FAIL %s:%d\n", name, __LINE__); } } while (0)

static int http_request(int port, const char *method, const char *path,
                        const char *body, char *resp, size_t respcap) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) { close(fd); return -1; }

    char req[8192];
    int bl = body ? (int)strlen(body) : 0;
    int n = snprintf(req, sizeof req,
        "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nConnection: close\r\n",
        method, path, port);
    if (body)
        n += snprintf(req + n, sizeof req - (size_t)n,
                      "Content-Type: application/json\r\nContent-Length: %d\r\n", bl);
    n += snprintf(req + n, sizeof req - (size_t)n, "\r\n");
    if (send(fd, req, (size_t)n, 0) != n) { close(fd); return -1; }
    if (body && send(fd, body, (size_t)bl, 0) != bl) { close(fd); return -1; }

    size_t total = 0;
    for (;;) {
        if (total + 1 >= respcap) break;
        ssize_t r = recv(fd, resp + total, respcap - 1 - total, 0);
        if (r <= 0) break;
        total += (size_t)r;
        resp[total] = 0;
    }
    close(fd);
    resp[total] = 0;
    return 0;
}

/* 从响应里取 HTTP 状态码。 */
static int status_code(const char *resp) {
    if (strncmp(resp, "HTTP/1.1 ", 9) != 0) return 0;
    return atoi(resp + 9);
}

/* 取 body（\r\n\r\n 之后）。 */
static const char *body_of(const char *resp) {
    const char *sep = strstr(resp, "\r\n\r\n");
    return sep ? sep + 4 : "";
}

int main(void) {
    setbuf(stdout, NULL);
    const char *dir = "runtime/test-cfgapi";
    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p runtime", dir);
    if (system(cmd) != 0) { printf("cfgapi: FATAL reset dir\n"); return 2; }

    const char *web = getenv("WEB_DIR");
    if (!web) web = "web";

    cfg_system_t sys;
    if (cfg_system_open(&sys, dir) != 0) { printf("cfgapi: FATAL system open\n"); return 2; }

    httpsrv_t srv;
    if (httpsrv_start(&srv, &sys, web, "127.0.0.1", 0) != 0) {
        printf("cfgapi: FATAL server start\n"); return 2;
    }
    int port = srv.port;
    printf("cfgapi: server on 127.0.0.1:%d web=%s\n", port, web);

    char resp[65536];

    /* 1) 前端页面 */
    CHECK(http_request(port, "GET", "/", NULL, resp, sizeof resp) == 0, "GET / request");
    CHECK(status_code(resp) == 200, "index returns 200");
    CHECK(strstr(body_of(resp), "配置变更控制台") != NULL, "frontend HTML served");
    CHECK(strstr(body_of(resp), "提交混合变更") != NULL, "frontend has mixed submit button");
    CHECK(strstr(body_of(resp), "NET (level 1") != NULL, "frontend shows hierarchy marker");

    /* 2) 健康检查 */
    CHECK(http_request(port, "GET", "/api/health", NULL, resp, sizeof resp) == 0, "health request");
    CHECK(status_code(resp) == 200 && strstr(body_of(resp), "\"ok\":true") != NULL, "health ok");

    /* 3) 初始配置来自数据库播种 */
    CHECK(http_request(port, "GET", "/api/config", NULL, resp, sizeof resp) == 0, "config request");
    CHECK(status_code(resp) == 200, "config 200");
    const char *cfgbody = body_of(resp);
    CHECK(strstr(cfgbody, "\"net\"") && strstr(cfgbody, "8080") &&
          strstr(cfgbody, "\"store\"") && strstr(cfgbody, "/var/lib/cfgstore"),
          "seed config read from db via API");

    /* 4) 前端提交网络变更 */
    const char *net_body =
        "{\"kind\":\"net\",\"net\":{\"listen_port\":\"18080\",\"max_conn\":\"512\"}}";
    CHECK(http_request(port, "POST", "/api/changes", net_body, resp, sizeof resp) == 0,
          "POST net request");
    CHECK(status_code(resp) == 200, "POST net 200");
    CHECK(strstr(body_of(resp), "\"ok\":true") != NULL, "POST net ok flag");
    CHECK(strstr(body_of(resp), "\"net_applied\":1") != NULL, "POST net applied flag");

    /* 5) 前端提交混合变更（两种配置同时改，必须走完） */
    const char *mix_body =
        "{\"kind\":\"mixed\",\"net\":{\"bind_addr\":\"0.0.0.0\",\"listen_port\":\"18443\"},"
        "\"store\":{\"data_dir\":\"/data/api\",\"cache_mb\":\"256\",\"fsync\":\"1\"}}";
    CHECK(http_request(port, "POST", "/api/changes", mix_body, resp, sizeof resp) == 0,
          "POST mixed request");
    CHECK(status_code(resp) == 200, "POST mixed 200");
    const char *mb = body_of(resp);
    CHECK(strstr(mb, "\"ok\":true") != NULL, "POST mixed ok");
    CHECK(strstr(mb, "\"net_applied\":1") && strstr(mb, "\"store_applied\":1"),
          "POST mixed applied both");
    long long mix_id = 0, mix_seq = 0;
    const char *p = strstr(mb, "\"change_id\":");
    if (p) mix_id = strtoll(p + 12, NULL, 10);
    p = strstr(mb, "\"log_seq\":");
    if (p) mix_seq = strtoll(p + 10, NULL, 10);
    CHECK(mix_id > 0 && mix_seq > 0, "mixed response carries id and log seq");

    /* 6) 配置已更新 */
    CHECK(http_request(port, "GET", "/api/config", NULL, resp, sizeof resp) == 0, "config reread");
    const char *cb = body_of(resp);
    CHECK(strstr(cb, "18443") != NULL && strstr(cb, "0.0.0.0") != NULL, "mixed net values live");
    CHECK(strstr(cb, "/data/api") != NULL && strstr(cb, "256") != NULL, "mixed store values live");

    /* 7) 变更日志接口 */
    CHECK(http_request(port, "GET", "/api/changes", NULL, resp, sizeof resp) == 0, "changes request");
    CHECK(status_code(resp) == 200, "changes list 200");
    const char *lb = body_of(resp);
    CHECK(strstr(lb, "\"records\"") != NULL, "records array");
    CHECK(strstr(lb, "\"kind\":3") != NULL, "log API contains mixed record kind=3");
    CHECK(strstr(lb, "18443") != NULL && strstr(lb, "/data/api") != NULL,
          "log API carries mixed payloads");

    /* 8) 非法提交被拒 */
    const char *bad = "{\"kind\":\"mixed\",\"net\":{\"x\":\"1\"}}"; /* mixed 缺 store */
    CHECK(http_request(port, "POST", "/api/changes", bad, resp, sizeof resp) == 0,
          "bad mixed request sent");
    CHECK(status_code(resp) == 400, "mixed without store -> 400");
    CHECK(strstr(body_of(resp), "\"ok\":false") != NULL, "error body ok=false");

    const char *badkind = "{\"kind\":\"weird\"}";
    CHECK(http_request(port, "POST", "/api/changes", badkind, resp, sizeof resp) == 0,
          "bad kind request sent");
    CHECK(status_code(resp) == 400, "unknown kind -> 400");

    /* 9) 404 */
    CHECK(http_request(port, "GET", "/nope", NULL, resp, sizeof resp) == 0, "unknown path");
    CHECK(status_code(resp) == 404, "unknown path -> 404");

    httpsrv_stop(&srv);
    cfg_system_close(&sys);

    printf("\ntest_cfgapi: %d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) { printf("test_cfgapi: PASS\n"); return 0; }
    printf("test_cfgapi: FAIL\n");
    return 1;
}
