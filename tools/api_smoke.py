#!/usr/bin/env python3
"""
tools/api_smoke.py —— cbserver 端到端冒烟（只用 Python 标准库）

覆盖题目最后一段的产品链路：
  注册回调（落 callbacks.jsonl）-> 列表接口显示状态 -> 未知处理器 400
  -> 事件入队、worker 广播、runs 增长 -> 删除成功 -> 第二次删除 404
  -> 立即批量回收并压缩回调表 -> 前端页面可访问且含状态面板
  -> 重启服务：active 回调按原 id 从回调表恢复，事件投递仍然有效。

用法： python3 tools/api_smoke.py
退出码：0 全部通过；1 有检查失败；2 环境/启动错误。
"""
import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SERVER = ROOT / "app" / "build" / "cbserver"
WEB_DIR = ROOT / "web"
BUILD = ROOT / "acceptance" / "build"


class SmokeFail(Exception):
    pass


# 本机测试服务直连：环境里配置了 HTTP 代理（且 no_proxy 的 `127.*`
# 通配不被 urllib 识别），所有请求强制绕过代理。
OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def check(cond, msg):
    if not cond:
        raise SmokeFail(msg)
    print(f"  [ok] {msg}")


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def wait_health(base, timeout=20.0):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        try:
            with OPENER.open(base + "/api/health", timeout=1) as r:
                if r.status == 200:
                    return json.loads(r.read().decode())
        except Exception as e:  # 服务还没起来
            last = e
            time.sleep(0.15)
    raise RuntimeError(f"health check failed: {last}")


def req(base, method, path, body=None, timeout=8):
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    r = urllib.request.Request(base + path, data=data, headers=headers,
                               method=method)
    try:
        with OPENER.open(r, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            return resp.status, json.loads(raw) if raw else {}
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return e.code, json.loads(raw)
        except json.JSONDecodeError:
            return e.code, {"raw": raw}


def wait_for(pred, timeout=10.0, interval=0.2, what="condition"):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        try:
            ok, info = pred()
            if ok:
                return info
            last = info
        except Exception as e:
            last = repr(e)
        time.sleep(interval)
    raise SmokeFail(f"timeout waiting for {what}: {last}")


def start_server(port, data_dir, log_path, reap_ms=100):
    env = os.environ.copy()
    env.update({
        "CB_PORT": str(port),
        "CB_DATA": str(data_dir),
        "CB_WEB_DIR": str(WEB_DIR),
        "CB_REAP_MS": str(reap_ms),
    })
    logf = open(log_path, "wb")
    proc = subprocess.Popen(
        [str(SERVER)], cwd=str(ROOT), env=env,
        stdout=logf, stderr=subprocess.STDOUT)
    base = f"http://127.0.0.1:{port}"
    try:
        wait_health(base)
    except Exception:
        logf.flush()
        tail = log_path.read_bytes()[-2000:].decode("utf-8", "replace")
        proc.terminate()
        raise RuntimeError(f"server failed to start;\n--- server log ---\n{tail}")
    return proc, logf, base


def stop_server(proc, logf):
    proc.terminate()
    try:
        proc.wait(timeout=8)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)
    logf.close()


def phase1(base):
    print("== phase 1: register / event / delete / reap / frontend ==")
    st, h = req(base, "GET", "/api/health")
    check(st == 200 and h.get("ok") is True, "GET /api/health 200")

    st, lst = req(base, "GET", "/api/callbacks")
    check(st == 200 and isinstance(lst.get("callbacks"), list),
          "GET /api/callbacks returns list")

    ids = []
    specs = [("event.log", "订单支付事件"),
             ("metric.count", "支付成功率指标"),
             ("audit.trace", "风控审计追踪")]
    for handler, label in specs:
        st, r = req(base, "POST", "/api/callbacks",
                    {"handler": handler, "label": label})
        check(st == 201 and r.get("ok") is True and isinstance(r.get("id"), int),
              f"register {handler} -> 201 id={r.get('id')}")
        ids.append(r["id"])

    st, r = req(base, "POST", "/api/callbacks",
                {"handler": "not.a.handler", "label": "x"})
    check(st == 400 and r.get("ok") is False,
          f"unknown handler rejected with 400 (got {st})")

    st, lst = req(base, "GET", "/api/callbacks")
    rows = {c["id"]: c for c in lst["callbacks"]}
    check(len(rows) == 3, f"callback table has 3 rows (got {len(rows)})")
    check(rows[ids[0]]["handler"] == "event.log" and
          rows[ids[0]]["label"] == "订单支付事件",
          "row fields (handler/label, UTF-8) round-trip")
    check(all(c["status"] == "active" for c in rows.values()),
          "all rows show active")

    for _ in range(2):
        st, r = req(base, "POST", "/api/events", {"event": 1})
        check(st == 202 and r.get("ok") is True,
              f"event enqueued (queued={r.get('queued')})")

    def runs_ready():
        st, lst = req(base, "GET", "/api/callbacks")
        rows = {c["id"]: c for c in lst["callbacks"]}
        return all(rows[i]["runs"] >= 2 for i in ids), \
            {i: rows[i]["runs"] for i in ids if i in rows}
    info = wait_for(runs_ready, what="each callback ran 2 events")
    print(f"  [ok] all three callbacks received both events: runs={info}")

    st, stt = req(base, "GET", "/api/stats")
    check(st == 200 and stt["events_processed"] >= 2 and
          stt["completed"] >= 6,
          f"stats accounting processed={stt.get('events_processed')} "
          f"completed={stt.get('completed')}")

    # 删除第二个回调：成功；再删一次：必须 404 失败。
    st, r = req(base, "DELETE", f"/api/callbacks/{ids[1]}")
    check(st == 200 and r.get("ok") is True,
          f"DELETE {ids[1]} first time -> 200")
    st, r = req(base, "DELETE", f"/api/callbacks/{ids[1]}")
    check(st == 404 and r.get("ok") is False and r.get("error") == "not_found",
          f"DELETE same id second time -> 404 not_found (got {st} {r.get('error')})")

    st, lst = req(base, "GET", "/api/callbacks")
    rows = {c["id"]: c for c in lst["callbacks"]}
    check(ids[1] in rows and rows[ids[1]]["status"] == "deleted",
          "deleted row shown as tombstone status=deleted")

    st, r = req(base, "POST", "/api/reap")
    check(st == 200 and r.get("reaped", 0) >= 1,
          f"POST /api/reap reaped={r.get('reaped')}")

    def compacted():
        st, lst = req(base, "GET", "/api/callbacks")
        ids_now = {c["id"] for c in lst["callbacks"]}
        return ids[1] not in ids_now, sorted(ids_now)
    kept = wait_for(compacted, what="compaction drops reaped row")
    print(f"  [ok] after batch reap+compact table ids={kept}")

    with OPENER.open(base + "/", timeout=5) as resp:
        html = resp.read().decode("utf-8")
        check(resp.status == 200 and "回调注册表" in html and
              "回调列表" in html and "/api/callbacks" in html,
              "frontend index served with status panel and API wiring")
    return ids


def phase2_restart(data_dir, ids):
    print("== phase 2: restart with same callback table ==")
    port = free_port()
    log_path = BUILD / "e2e-server-restart.log"
    proc, logf, base = start_server(port, data_dir, log_path)
    try:
        st, lst = req(base, "GET", "/api/callbacks")
        rows = {c["id"]: c for c in lst["callbacks"]}
        check(set(rows) == {ids[0], ids[2]},
              f"after restart active ids preserve {ids[0]},{ids[2]}; "
              f"got {sorted(rows)}")
        check(all(c["status"] == "active" for c in rows.values()),
              "restored rows are active")

        table = (data_dir / "callbacks.jsonl").read_text(encoding="utf-8")
        check(str(ids[0]) in table and str(ids[2]) in table,
              "persisted callback table contains restored ids")

        req(base, "POST", "/api/events", {"event": 42})

        def restored_runs():
            st, lst = req(base, "GET", "/api/callbacks")
            rows = {c["id"]: c for c in lst["callbacks"]}
            return rows[ids[0]]["runs"] >= 1 and rows[ids[2]]["runs"] >= 1, \
                {i: rows.get(i, {}).get("runs") for i in (ids[0], ids[2])}
        info = wait_for(restored_runs, what="restored callbacks receive events")
        print(f"  [ok] restored callbacks dispatched after restart: runs={info}")
        print("E2E_RESTART_OK")
    finally:
        stop_server(proc, logf)


def main():
    if not SERVER.exists():
        print(f"server binary missing: {SERVER}; run `make -C app` first",
              file=sys.stderr)
        return 2
    BUILD.mkdir(parents=True, exist_ok=True)
    data_dir = Path(tempfile.mkdtemp(prefix="cb-e2e-data-", dir=str(BUILD)))
    log_path = BUILD / "e2e-server.log"
    port = free_port()
    proc = logf = None
    try:
        proc, logf, base = start_server(port, data_dir, log_path, reap_ms=60000)
        ids = phase1(base)
        stop_server(proc, logf)
        proc = logf = None
        phase2_restart(data_dir, ids)
        print("E2E_SMOKE_OK")
        return 0
    except SmokeFail as e:
        print(f"E2E_FAIL: {e}", file=sys.stderr)
        if logf is not None:
            try:
                logf.flush()
                tail = log_path.read_bytes()[-3000:].decode("utf-8", "replace")
                print("--- server log tail ---\n" + tail, file=sys.stderr)
            except Exception:
                pass
        return 1
    except Exception as e:
        print(f"E2E_ERROR: {type(e).__name__}: {e}", file=sys.stderr)
        return 2
    finally:
        if proc is not None:
            try:
                stop_server(proc, logf)
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
