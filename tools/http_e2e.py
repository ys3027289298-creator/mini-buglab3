#!/usr/bin/env python3
"""HTTP + 前端 + 数据库 + 变更日志的端到端走完检查。

由 tools/http_e2e.sh 启动 cfgserver 后调用：
  - GET  /            前端控制台（关键标记）
  - GET  /api/config  数据库播种配置
  - POST /api/changes 网络 / 存储 / 混合（前端同款 JSON 接口）
  - GET  /api/changes 变更日志接口
  - 直接核对 runtime/e2e/cfg.db（SQLite）与 runtime/e2e/change.log（存储日志）

输出 artifacts/measure/http_e2e.json，失败退出码 1。
"""
import json
import os
import sqlite3
import sys
import time
import urllib.request
import urllib.error

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "artifacts", "measure", "http_e2e.json")
BASE = os.environ.get("E2E_BASE", "http://127.0.0.1:18080")
DATA_DIR = os.path.join(ROOT, os.environ.get("E2E_DIR", "runtime/e2e"))

steps = []


def record(name, ok, detail):
    steps.append({"name": name, "ok": bool(ok), "detail": str(detail)[:500]})
    print(("ok   " if ok else "FAIL ") + name + ("  " + str(detail)[:160] if detail else ""))


def http(method, path, body=None):
    url = BASE + path
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(url, data=data, method=method)
    if data is not None:
        req.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            raw = resp.read().decode("utf-8", "replace")
            return resp.status, dict(resp.headers), raw
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read().decode("utf-8", "replace")


def wait_ready():
    for _ in range(60):
        try:
            st, _, raw = http("GET", "/api/health")
            if st == 200 and '"ok":true' in raw.replace(" ", ""):
                return True
        except Exception:
            pass
        time.sleep(0.25)
    return False


def main():
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    ready = wait_ready()
    record("server_ready", ready, BASE)
    if not ready:
        write_result(False)
        return 1

    st, _, html = http("GET", "/")
    record("frontend_index_200", st == 200, f"status={st} bytes={len(html)}")
    for marker in ("配置变更控制台", "提交混合变更", "NET (level 1", "/api/changes"):
        record(f"frontend_marker:{marker}", marker in html, "")

    st, _, raw = http("GET", "/api/config")
    try:
        cfg = json.loads(raw)
    except Exception:
        cfg = {}
    record("api_config_seed", st == 200 and cfg.get("net", {}).get("listen_port") == "8080"
           and cfg.get("store", {}).get("data_dir") == "/var/lib/cfgstore",
           f"status={st} net={cfg.get('net')} store={cfg.get('store')}")

    st, _, raw = http("POST", "/api/changes",
                     {"kind": "net", "net": {"listen_port": "18080", "max_conn": "512"}})
    net_resp = json.loads(raw) if raw else {}
    record("post_net_change", st == 200 and net_resp.get("ok") and net_resp.get("net_applied") == 1,
           f"status={st} resp={raw[:200]}")

    st, _, raw = http("POST", "/api/changes",
                     {"kind": "store", "store": {"cache_mb": "256", "fsync": "1"}})
    store_resp = json.loads(raw) if raw else {}
    record("post_store_change", st == 200 and store_resp.get("ok") and store_resp.get("store_applied") == 1,
           f"status={st} resp={raw[:200]}")

    mixed_body = {"kind": "mixed",
                  "net": {"bind_addr": "0.0.0.0", "listen_port": "18443", "max_conn": "4096"},
                  "store": {"data_dir": "/data/e2e-mixed", "cache_mb": "1024", "fsync": "1"}}
    st, _, raw = http("POST", "/api/changes", mixed_body)
    mix = json.loads(raw) if raw else {}
    record("post_mixed_change_completes",
           st == 200 and mix.get("ok") and mix.get("net_applied") == 1
           and mix.get("store_applied") == 1 and mix.get("change_id", 0) > 0,
           f"status={st} resp={raw[:240]}")
    mixed_id = mix.get("change_id")

    st, _, raw = http("GET", "/api/config")
    cfg2 = json.loads(raw) if raw else {}
    record("mixed_values_live_via_api",
           cfg2.get("net", {}).get("listen_port") == "18443"
           and cfg2.get("net", {}).get("bind_addr") == "0.0.0.0"
           and cfg2.get("store", {}).get("data_dir") == "/data/e2e-mixed"
           and cfg2.get("store", {}).get("cache_mb") == "1024",
           json.dumps(cfg2, ensure_ascii=False)[:300])

    st, _, raw = http("GET", "/api/changes")
    log_api = json.loads(raw) if raw else {}
    recs = log_api.get("records", [])
    mixed_recs = [r for r in recs if r.get("kind") == 3 and "18443" in json.dumps(r, ensure_ascii=False)]
    record("api_changes_lists_mixed", st == 200 and len(recs) >= 3 and bool(mixed_recs),
           f"records={len(recs)} mixed_matches={len(mixed_recs)}")

    # 直接核对 SQLite 权威库
    db_path = os.path.join(DATA_DIR, "cfg.db")
    db_ok, db_detail = False, f"db missing: {db_path}"
    try:
        con = sqlite3.connect(db_path)
        cur = con.cursor()
        port = cur.execute("SELECT value FROM config_net WHERE key='listen_port'").fetchone()
        ddir = cur.execute("SELECT value FROM config_store WHERE key='data_dir'").fetchone()
        req = cur.execute("SELECT kind,status FROM change_requests WHERE id=?", (mixed_id,)).fetchone()
        con.close()
        db_ok = port and port[0] == "18443" and ddir and ddir[0] == "/data/e2e-mixed" \
            and req and req[0] == 3 and req[1] == "APPLIED"
        db_detail = f"listen_port={port}, data_dir={ddir}, mixed_request={req}"
    except Exception as e:
        db_detail = f"sqlite error: {e}"
    record("database_rows_verified", db_ok, db_detail)

    # 直接核对存储变更日志文件
    log_path = os.path.join(DATA_DIR, "change.log")
    log_text = ""
    try:
        with open(log_path, encoding="utf-8") as f:
            log_text = f.read()
    except Exception as e:
        record("changelog_file_exists", False, str(e))
    log_file_ok = ("\"kind\":3" in log_text and "18443" in log_text
                   and "/data/e2e-mixed" in log_text and log_text.count("\n") >= 3)
    record("storage_change_log_file_verified", log_file_ok,
           f"lines={log_text.count(chr(10))} bytes={len(log_text)}")

    # 非法请求
    st, _, raw = http("POST", "/api/changes", {"kind": "mixed", "net": {"a": "1"}})
    record("invalid_mixed_rejected_400", st == 400 and '"ok":false' in raw.replace(" ", ""),
           f"status={st}")

    passed = sum(1 for s in steps if s["ok"])
    result = {"dataset": "http_frontend_e2e", "base": BASE, "data_dir": DATA_DIR,
              "checks_total": len(steps), "checks_passed": passed,
              "all_pass": passed == len(steps), "steps": steps}
    with open(OUT, "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=2)
    print(f"http_e2e: {passed}/{len(steps)} checks -> {os.path.relpath(OUT, ROOT)}")
    return 0 if passed == len(steps) else 1


def write_result(ok):
    with open(OUT, "w", encoding="utf-8") as f:
        json.dump({"dataset": "http_frontend_e2e", "all_pass": ok, "steps": steps},
                  f, ensure_ascii=False, indent=2)


if __name__ == "__main__":
    sys.exit(main())
