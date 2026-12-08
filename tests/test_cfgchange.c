#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "cfgchange.h"
#include "minjson.h"
#include "changelog.h"

/* 配置变更系统的功能验收（混合变更必须走完 + 数据库读 + 变更日志落存储）。 */

static int g_checks = 0, g_failures = 0;

#define CHECK(cond, name) do { \
    g_checks++; \
    if (cond) { printf("  ok   %s\n", name); } \
    else { g_failures++; printf("  FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

static void reset_dir(const char *dir) {
    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) { /* 忽略：目录可能不存在 */ }
    mkdir("runtime", 0755);
}

static int config_has(cfg_system_t *s, int kind, const char *key, const char *expect) {
    char buf[16384];
    if (cfgdb_config_object_json(&s->db, kind, buf, sizeof buf) != 0) return 0;
    char pat[256];
    snprintf(pat, sizeof pat, "\"%s\":\"%s\"", key, expect);
    return strstr(buf, pat) != NULL;
}

int main(void) {
    setbuf(stdout, NULL);
    const char *dir = "runtime/test-cfgchange";
    reset_dir(dir);

    cfg_system_t sys;
    if (cfg_system_open(&sys, dir) != 0) {
        printf("test_cfgchange: FATAL open system\n");
        return 2;
    }

    /* 1) 网络单类变更（经接口同款 submit：落库 -> 读回 -> 加锁应用 -> 日志） */
    cfg_change_req_t req;
    cfg_change_result_t res;
    memset(&req, 0, sizeof req);
    req.kind = CFG_CHANGE_NET;
    req.net_json = "{\"listen_port\":\"9090\",\"max_conn\":\"2048\"}";
    memset(&res, 0, sizeof res);
    int rc = cfg_change_submit(&sys, &req, &res);
    printf("net submit rc=%d %s\n", rc, res.message);
    CHECK(rc == 0, "net change completes");
    CHECK(res.request_id > 0, "net change got db request id");
    CHECK(res.net_applied == 1 && res.store_applied == 0, "net flags");
    CHECK(res.log_seq == 1, "first log seq == 1");
    CHECK(config_has(&sys, CFG_KIND_NET, "listen_port", "9090"), "net config persisted to db");
    CHECK(config_has(&sys, CFG_KIND_NET, "max_conn", "2048"), "net max_conn persisted");

    /* 2) 存储单类变更 */
    memset(&req, 0, sizeof req);
    req.kind = CFG_CHANGE_STORE;
    req.store_json = "{\"cache_mb\":\"512\",\"fsync\":\"0\"}";
    memset(&res, 0, sizeof res);
    rc = cfg_change_submit(&sys, &req, &res);
    printf("store submit rc=%d %s\n", rc, res.message);
    CHECK(rc == 0, "store change completes");
    CHECK(res.store_applied == 1 && res.net_applied == 0, "store flags");
    CHECK(config_has(&sys, CFG_KIND_STORE, "cache_mb", "512"), "store cache_mb persisted");
    CHECK(config_has(&sys, CFG_KIND_STORE, "fsync", "0"), "store fsync persisted");

    /* 3) 混合变更：同时改两种配置，必须走完 */
    memset(&req, 0, sizeof req);
    req.kind = CFG_CHANGE_MIXED;
    req.net_json = "{\"bind_addr\":\"0.0.0.0\",\"listen_port\":\"8443\"}";
    req.store_json = "{\"data_dir\":\"/data/cfg\",\"cache_mb\":\"1024\"}";
    memset(&res, 0, sizeof res);
    rc = cfg_change_submit(&sys, &req, &res);
    printf("mixed submit rc=%d id=%lld seq=%lld %s\n", rc,
           (long long)res.request_id, (long long)res.log_seq, res.message);
    CHECK(rc == 0, "MIXED change completes (both kinds)");
    CHECK(res.net_applied == 1 && res.store_applied == 1, "mixed applied both kinds");
    CHECK(config_has(&sys, CFG_KIND_NET, "bind_addr", "0.0.0.0"), "mixed net value in db");
    CHECK(config_has(&sys, CFG_KIND_NET, "listen_port", "8443"), "mixed net port in db");
    CHECK(config_has(&sys, CFG_KIND_STORE, "data_dir", "/data/cfg"), "mixed store dir in db");
    CHECK(config_has(&sys, CFG_KIND_STORE, "cache_mb", "1024"), "mixed store cache in db");

    /* 请求行状态应为 APPLIED */
    cfg_request_row_t row;
    CHECK(cfgdb_get_request(&sys.db, res.request_id, &row) == 0, "mixed request row readable");
    CHECK(strcmp(row.status, "APPLIED") == 0, "mixed request status APPLIED");
    CHECK(row.kind == CFG_KIND_MIXED, "mixed request kind stored");

    /* 4) 变更日志文件：记录数与内容核对 */
    cl_record_t recs[64];
    int n = changelog_read_all(&sys.log, recs, 64);
    CHECK(n == 3, "changelog has exactly 3 records");
    if (n == 3) {
        CHECK(recs[2].kind == CFG_CHANGE_MIXED, "last log record is mixed");
        CHECK(recs[2].seq == 3, "mixed log seq == 3");
        CHECK(strstr(recs[2].net_json, "8443") != NULL, "mixed log carries net payload");
        CHECK(strstr(recs[2].store_json, "/data/cfg") != NULL, "mixed log carries store payload");
        CHECK(recs[0].kind == CFG_CHANGE_NET && recs[1].kind == CFG_CHANGE_STORE,
              "log kind order net then store");
    }
    FILE *lf = fopen(changelog_path(&sys.log), "r");
    CHECK(lf != NULL, "change.log file exists on storage");
    if (lf) fclose(lf);

    /* 5) 数据库队列路径：直接插一条 PENDING 混合请求，由 process_pending 从库读并应用 */
    long long qid = cfgdb_insert_request(&sys.db, CFG_CHANGE_MIXED,
        "{\"listen_port\":\"9999\"}", "{\"cache_mb\":\"2048\"}");
    CHECK(qid > 0, "seed pending mixed request in db");
    memset(&res, 0, sizeof res);
    rc = cfg_change_process_pending(&sys, qid, &res);
    CHECK(rc == 0, "process_pending (read content from db) completes");
    CHECK(res.net_applied == 1 && res.store_applied == 1, "queued mixed applied both");
    CHECK(config_has(&sys, CFG_KIND_NET, "listen_port", "9999"), "queued net value applied");
    CHECK(config_has(&sys, CFG_KIND_STORE, "cache_mb", "2048"), "queued store value applied");

    /* 6) 前提契约的直接使用：手动按层级持锁后调用 _locked 内层体 */
    jval_t *no = json_parse("{\"max_conn\":\"4096\"}", 19);
    jval_t *so = json_parse("{\"fsync\":\"1\"}", 13);
    CHECK(no && so, "test payloads parsed");
    cfg_change_req_t direct;
    memset(&direct, 0, sizeof direct);
    direct.kind = CFG_CHANGE_MIXED;
    direct.request_id = 0;
    direct.net_json = "{\"max_conn\":\"4096\"}";
    direct.store_json = "{\"fsync\":\"1\"}";
    cfg_change_result_t dr;
    memset(&dr, 0, sizeof dr);
    pthread_mutex_lock(&sys.net_mu);
    pthread_mutex_lock(&sys.store_mu); /* 严格 NET -> STORE */
    rc = cfg_change_apply_locked(&sys, &direct, no, so, &dr);
    pthread_mutex_unlock(&sys.store_mu);
    pthread_mutex_unlock(&sys.net_mu);
    CHECK(rc == 0, "apply_locked with caller-held hierarchy completes");
    CHECK(dr.net_applied && dr.store_applied, "direct locked core applied both");
    json_free(no); json_free(so);

    /* 7) 非法请求必须被拒绝且不产生日志/不崩溃 */
    memset(&req, 0, sizeof req);
    req.kind = 99;
    memset(&res, 0, sizeof res);
    rc = cfg_change_submit(&sys, &req, &res);
    CHECK(rc != 0, "bad kind rejected");
    memset(&req, 0, sizeof req);
    req.kind = CFG_CHANGE_NET;
    req.net_json = "{not json";
    memset(&res, 0, sizeof res);
    rc = cfg_change_submit(&sys, &req, &res);
    CHECK(rc != 0, "malformed json rejected");

    cfg_system_close(&sys);

    printf("\ntest_cfgchange: %d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) { printf("test_cfgchange: PASS\n"); return 0; }
    printf("test_cfgchange: FAIL\n");
    return 1;
}
