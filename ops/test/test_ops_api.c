/* 运维接口自测：在同一进程内用 socketpair 驱动 fd_ops_handle_http，
 * 不经过监听/accept/网络命名空间，验证响应体与真实生命周期指标一致。 */
#include "fd_ops_api.h"
#include "fdlife.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL %s\n", msg); fails++; } \
    else printf("ok   %s\n", msg); \
} while (0)

static int request(const char *line, char *out, size_t cap) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    ssize_t w = write(sv[0], line, strlen(line));
    (void)w;
    fd_ops_handle_http(sv[1]);
    ssize_t n = read(sv[0], out, cap - 1);
    close(sv[0]);
    close(sv[1]);
    if (n < 0) return -1;
    out[n] = '\0';
    return 0;
}

int main(void) {
    int fails = 0;
    fdlife_init();
    char out[512];
    char expect[128];

    /* 基线上限：无存活句柄 */
    int rc = request("GET /api/fd HTTP/1.1\r\nHost: x\r\n\r\n", out, sizeof out);
    CHECK(rc == 0 && strstr(out, "200 OK") != NULL, "/api/fd 返回 200");
    snprintf(expect, sizeof expect,
             "{\"live\":%u,\"capacity\":%u,\"open_failures\":%lu}",
             fdlife_live(), fdlife_capacity(), fdlife_open_failures());
    CHECK(strstr(out, expect) != NULL, "/api/fd 体与 fdlife 指标一致");
    CHECK(strstr(out, "Content-Length:") != NULL, "/api/fd 带 Content-Length");

    /* 打开 3 个句柄，live 必须变成 3 */
    fdlife_open_rw("/tmp/ops_st_1", "selftest");
    fdlife_open_rw("/tmp/ops_st_2", "selftest");
    fdlife_open_rw("/tmp/ops_st_3", "selftest");
    rc = request("GET /api/fd HTTP/1.1\r\n\r\n", out, sizeof out);
    snprintf(expect, sizeof expect, "\"live\":%u", fdlife_live());
    CHECK(rc == 0 && strstr(out, expect) != NULL && fdlife_live() == 3,
          "/api/fd 反映 3 个存活句柄");
    fdlife_init();

    /* 打开失败计数 */
    fdlife_open_ro("/tmp/ops_does_not_exist", "selftest");
    rc = request("GET /api/fd HTTP/1.1\r\n\r\n", out, sizeof out);
    snprintf(expect, sizeof expect, "\"open_failures\":%lu", fdlife_open_failures());
    CHECK(rc == 0 && strstr(out, expect) != NULL && fdlife_open_failures() >= 1,
          "/api/fd 反映打开失败计数");
    fdlife_init();

    rc = request("GET /api/health HTTP/1.1\r\n\r\n", out, sizeof out);
    CHECK(rc == 0 && strstr(out, "200 OK") && strstr(out, "{\"ok\":true}"),
          "/api/health 返回 ok");

    rc = request("GET /nope HTTP/1.1\r\n\r\n", out, sizeof out);
    CHECK(rc == 0 && strstr(out, "404 Not Found") != NULL, "未知路径返回 404");

    printf("ops_selftest: %s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
