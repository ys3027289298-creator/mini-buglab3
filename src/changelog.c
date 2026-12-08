#include "changelog.h"
#include "cfgdb.h"
#include "minjson.h"

#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>

static int ensure_dir(const char *dir) {
    if (mkdir(dir, 0755) == 0) return 0;
    if (errno == EEXIST) return 0;
    return -1;
}

int changelog_open(changelog_t *cl, const char *dir) {
    memset(cl, 0, sizeof(*cl));
    if (ensure_dir(dir) != 0) return -1;
    snprintf(cl->path, sizeof cl->path, "%s/change.log", dir);

    assert(pthread_mutex_init(&cl->mu, NULL) == 0);
    cl->fd = open(cl->path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (cl->fd < 0) return -1;
    const char *fsync_env = getenv("CHANGELOG_FSYNC");
    cl->per_record_fsync = fsync_env && fsync_env[0] == '1';

    /* 按已有行数恢复序号（每条记录恰好一行、一个换行）。 */
    FILE *f = fopen(cl->path, "r");
    if (f) {
        char buf[4096];
        size_t n;
        long long lines = 0;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0)
            for (size_t i = 0; i < n; i++) if (buf[i] == '\n') lines++;
        fclose(f);
        cl->seq = lines;
    }
    return 0;
}

void changelog_close(changelog_t *cl) {
    if (cl->fd >= 0) {
        /* 关闭前统一刷盘：默认热路径不逐条 fsync，进程/服务退出时保证落盘。 */
        fsync(cl->fd);
        close(cl->fd);
        cl->fd = -1;
    }
    pthread_mutex_destroy(&cl->mu);
}

const char *changelog_path(const changelog_t *cl) { return cl->path; }

void changelog_lock(changelog_t *cl) { assert(pthread_mutex_lock(&cl->mu) == 0); }
void changelog_unlock(changelog_t *cl) { assert(pthread_mutex_unlock(&cl->mu) == 0); }

static int write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

long long changelog_append_locked(changelog_t *cl, const cl_record_t *r) {
    cl->seq++;
    long long seq = cl->seq;

    /* 载荷本身是紧凑 JSON 对象文本，直接作为 JSON 字段嵌入。 */
    char line[12000];
    int n = snprintf(line, sizeof line,
        "{\"seq\":%lld,\"ts_ms\":%lld,\"change_id\":%lld,\"kind\":%d,"
        "\"result\":%d,\"net\":%s,\"store\":%s}\n",
        seq, r->ts_ms ? r->ts_ms : cfg_now_ms(), r->change_id, r->kind, r->result,
        r->net_json[0] ? r->net_json : "null",
        r->store_json[0] ? r->store_json : "null");
    if (n < 0 || (size_t)n >= sizeof line) return -1;

    if (write_all(cl->fd, line, (size_t)n) != 0) return -1;
    /* 默认只 write（O_APPEND 落页缓存，其他进程立即可读，验收可核对）；
     * 仅在 CHANGELOG_FSYNC=1 的耐久模式下逐条 fsync。关闭时总会 fsync 一次。 */
    if (cl->per_record_fsync && fsync(cl->fd) != 0) return -1;
    return seq;
}

long long changelog_append(changelog_t *cl, const cl_record_t *r) {
    changelog_lock(cl);
    long long seq = changelog_append_locked(cl, r);
    changelog_unlock(cl);
    return seq;
}

int changelog_read_all(changelog_t *cl, cl_record_t *out, int max) {
    (void)cl;
    FILE *f = fopen(changelog_path(cl), "r");
    if (!f) return 0;
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    int count = 0;
    while ((len = getline(&line, &cap, f)) > 0 && count < max) {
        jval_t *j = json_parse(line, (size_t)len);
        if (!j) continue;
        cl_record_t *r = &out[count++];
        memset(r, 0, sizeof(*r));
        const jval_t *v;
        if ((v = json_obj_get(j, "seq")) && v->type == J_NUM) r->seq = (long long)v->number;
        if ((v = json_obj_get(j, "ts_ms")) && v->type == J_NUM) r->ts_ms = (long long)v->number;
        if ((v = json_obj_get(j, "change_id")) && v->type == J_NUM) r->change_id = (long long)v->number;
        if ((v = json_obj_get(j, "kind")) && v->type == J_NUM) r->kind = (int)v->number;
        if ((v = json_obj_get(j, "result")) && v->type == J_NUM) r->result = (int)v->number;
        const jval_t *net = json_obj_get(j, "net");
        if (net && net->type == J_OBJ) {
            char *s = json_dump(net);
            if (s) { snprintf(r->net_json, sizeof r->net_json, "%s", s); free(s); }
        }
        const jval_t *store = json_obj_get(j, "store");
        if (store && store->type == J_OBJ) {
            char *s = json_dump(store);
            if (s) { snprintf(r->store_json, sizeof r->store_json, "%s", s); free(s); }
        }
        json_free(j);
    }
    free(line);
    fclose(f);
    return count;
}
