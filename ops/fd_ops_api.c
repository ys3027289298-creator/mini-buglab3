#include "fd_ops_api.h"
#include "fdlife.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void reply(int fd, int code, const char *body) {
    char buf[192];
    int n = snprintf(buf, sizeof buf,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: application/json\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n\r\n%s",
                     code, code == 200 ? "OK" : "Not Found",
                     strlen(body), body);
    if (n > 0) {
        ssize_t w = write(fd, buf, (size_t)n);
        (void)w;
    }
}

static int starts_with(const char *s, const char *prefix) {
    size_t n = strlen(prefix);
    return strncmp(s, prefix, n) == 0;
}

void fd_ops_handle_http(int fd) {
    char req[256];
    ssize_t n = read(fd, req, sizeof req - 1);
    if (n <= 0) {
        reply(fd, 404, "{\"error\":\"bad request\"}");
        return;
    }
    req[n] = '\0';

    if (starts_with(req, "GET /api/fd ") || starts_with(req, "GET /api/fd?" ) ||
        strcmp(req, "GET /api/fd") == 0) {
        char body[128];
        snprintf(body, sizeof body,
                 "{\"live\":%u,\"capacity\":%u,\"open_failures\":%lu}",
                 fdlife_live(), fdlife_capacity(), fdlife_open_failures());
        reply(fd, 200, body);
    } else if (starts_with(req, "GET /api/health")) {
        reply(fd, 200, "{\"ok\":true}");
    } else {
        reply(fd, 404, "{\"error\":\"not found\"}");
    }
}
