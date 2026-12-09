#!/usr/bin/env python3
"""e2e_check.py —— alloc0 全链路验收：

  C 核心 (build/liballoc0.so) -> ctypes 桥 -> HTTP 服务
  -> SQLite alloc_records 分配表 -> GET /api/allocations -> 前端 index.html

覆盖工单八条中可在服务端链路验证的部分：零字节记录/只读探针/写被拒、
1 字节可写、0..64MiB 档位、释放后再申请地址不同、DB 落库核对、
前端页面包含按接口显示申请字节数的表格。

仅用标准库。退出码 0 = 全部通过。
"""
from __future__ import annotations

import json
import os
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SERVER = ROOT / "server" / "server.py"
INDEX = ROOT / "server" / "web" / "index.html"
LIB = ROOT / "build" / "liballoc0.so"
PROBE = ROOT / "build" / "probe_alloc0"

FAILURES: list[str] = []


def check(cond: bool, msg: str) -> None:
    print(("  PASS " if cond else "  FAIL ") + msg)
    if not cond:
        FAILURES.append(msg)


def free_port() -> int:
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def http(method: str, base: str, path: str, body: dict | None = None,
         expect_status: int | None = None, retries: int = 4):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(base + path, data=data, method=method,
                                 headers={"Content-Type": "application/json"})
    last_exc: Exception | None = None
    for attempt in range(retries):
        try:
            with urllib.request.urlopen(req, timeout=20) as resp:
                raw = resp.read().decode("utf-8")
                status = resp.status
            break
        except urllib.error.HTTPError as exc:
            raw = exc.read().decode("utf-8", errors="replace")
            status = exc.code
            break
        except (urllib.error.URLError, TimeoutError, ConnectionError) as exc:
            # 共享机器高负载时 loopback 连接也可能偶发超时/拒绝，退避重试。
            last_exc = exc
            time.sleep(0.5 * (attempt + 1))
    else:
        raise last_exc if last_exc else RuntimeError(f"HTTP {method} {path} failed")
    try:
        payload = json.loads(raw)
    except json.JSONDecodeError:
        payload = {"_raw": raw}
    if expect_status is not None:
        check(status == expect_status, f"{method} {path} HTTP {status}=={expect_status}")
    return status, payload


def wait_health(base: str, timeout: float = 20.0) -> dict:
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            _, payload = http("GET", base, "/api/health")
            if payload.get("ok"):
                return payload
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(0.3)
    raise RuntimeError(f"server 未就绪: {last}")


def main() -> int:
    print("== alloc0 server E2E ==")
    for artifact, target in ((LIB, "make liballoc0"), (PROBE, "make probe-alloc0")):
        if not artifact.exists():
            print(f"构建 {artifact.name} ...")
            subprocess.run(["make", "-C", str(ROOT),
                            "liballoc0" if artifact == LIB else "probe-alloc0"],
                           check=True)
    check(LIB.exists(), f"C 共享库存在: {LIB.relative_to(ROOT)}")
    check(PROBE.exists(), f"黑盒探针存在: {PROBE.relative_to(ROOT)}")
    check(INDEX.exists(), "前端页面存在 server/web/index.html")

    workdir = Path(tempfile.mkdtemp(prefix="alloc0_e2e_"))
    db_path = workdir / "alloc_e2e.db"
    log_path = workdir / "server.log"
    port = free_port()
    env = os.environ.copy()
    env["PYTHONPATH"] = str(ROOT / "server")
    env["ALLOC0_LIB"] = str(LIB)
    env["ALLOC0_PROBE"] = str(PROBE)

    log_f = open(log_path, "w", encoding="utf-8")
    proc = subprocess.Popen(
        [sys.executable, str(SERVER), "--host", "127.0.0.1", "--port", str(port),
         "--db", str(db_path), "--lib", str(LIB)],
        cwd=str(ROOT), env=env, stdout=log_f, stderr=subprocess.STDOUT,
    )
    base = f"http://127.0.0.1:{port}"
    try:
        health = wait_health(base)
        check(health["ok"] is True, "GET /api/health 返回 ok")
        check(health["core"]["alloc_count"] >= 0, "health 携带 C 核心计数")

        # --- 零字节分配（指标 1/2） ---
        st, resp = http("POST", base, "/api/alloc", {"n": 0, "elem": 16}, 201)
        z = resp.get("record", {})
        zid = z.get("id")
        check(z.get("requested_bytes") == 0, f"零分配记录 requested_bytes=0 (got {z.get('requested_bytes')})")
        check(z.get("result_kind") == "zero_guard", f"零分配类型 zero_guard (got {z.get('result_kind')})")
        check(bool(z.get("ptr_hex")), f"零分配返回非空只读指针 {z.get('ptr_hex')}")
        check(int(z.get("usable_size", -1)) == 0, "零块 usable_size=0")

        # --- 指标 4：经 HTTP 触发子进程写探针，必须失败 ---
        st, resp = http("POST", base, "/api/probe-zero", {"id": zid}, 200)
        probe = resp.get("probe", {})
        check(probe.get("write_failed") is True,
              f"HTTP 写探针报告 write_failed=true (rc={probe.get('returncode')})")
        rc = probe.get("returncode")
        check(rc is not None and (rc < 0 or rc != 0), f"探针子进程异常终止/非零退出 rc={rc}")

        # 直接跑黑盒探针：零写必须被 SIGSEGV 杀死（-11）
        direct = subprocess.run([str(PROBE), "0", "16", "1"], capture_output=True, text=True)
        check(direct.returncode < 0 and "WRITE_OK" not in direct.stdout,
              f"probe_alloc0 0 16 1 被信号杀死 rc={direct.returncode}（期望 -11）")

        # 服务端 /api/write 对零块必须拒绝（409 + write_failed），且不拖垮服务
        st, resp = http("POST", base, "/api/write", {"id": zid, "data_hex": "5a"}, 409)
        check(resp.get("write_failed") is True, "/api/write 对零块返回 write_failed=true")
        _, health2 = http("GET", base, "/api/health")
        check(health2.get("ok") is True, "零块错误写入后服务仍然存活")

        # --- 指标 3：1 字节块 ---
        _, resp = http("POST", base, "/api/alloc", {"bytes": 1}, 201)
        one = resp["record"]
        check(one["requested_bytes"] == 1 and one["usable_size"] >= 1,
              f"1 字节块 usable={one['usable_size']} >= 1")
        _, resp = http("POST", base, "/api/write", {"id": one["id"], "data_hex": "3c"}, 200)
        check(resp.get("written") == 1 and resp.get("readback_hex") == "3c",
              f"1 字节写入/回读 {resp.get('readback_hex')}")
        _, resp = http("POST", base, "/api/free", {"id": one["id"]}, 200)
        check(resp["record"]["status"] == "freed", "1 字节块释放后状态 freed")

        # --- 指标 7：档位 sweep（服务端链路），含边界写与释放 ---
        tiers = [0, 1, 2, 16, 4096, 65536, 1048576, 16777216, 67108864]
        tier_ids: list[int] = []
        for s in tiers:
            body = {"n": 0, "elem": 16} if s == 0 else {"bytes": s}
            _, resp = http("POST", base, "/api/alloc", body, 201)
            rec = resp["record"]
            rid = rec["id"]
            tier_ids.append(rid)
            check(rec["requested_bytes"] == s, f"档位 {s} 记录字节数正确")
            if s == 0:
                _, pr = http("POST", base, "/api/probe-zero", {"id": rid}, 200)
                check(pr["probe"]["write_failed"], f"档位 0 写失败")
            else:
                _, w1 = http("POST", base, "/api/write",
                             {"id": rid, "data_hex": "a5", "offset": 0}, 200)
                _, w2 = http("POST", base, "/api/write",
                             {"id": rid, "data_hex": "5a", "offset": s - 1}, 200)
                check(w1.get("ok") and w2.get("ok"), f"档位 {s} 首/末字节可写")
                _, rd = http("POST", base, "/api/read",
                             {"id": rid, "length": 1, "offset": s - 1}, 200)
                check(rd.get("data_hex") == "5a", f"档位 {s} 末字节回读=5a")
            _, fr = http("POST", base, "/api/free", {"id": rid}, 200)
            check(fr["record"]["status"] == "freed", f"档位 {s} 释放成功")

        # --- 指标 8：释放后再申请得到不同块（经接口指针核对） ---
        _, r1 = http("POST", base, "/api/alloc", {"bytes": 16}, 201)
        p1 = r1["record"]["ptr_hex"]; id1 = r1["record"]["id"]
        http("POST", base, "/api/free", {"id": id1}, 200)
        _, r2 = http("POST", base, "/api/alloc", {"bytes": 16}, 201)
        p2 = r2["record"]["ptr_hex"]; id2 = r2["record"]["id"]
        check(p1 and p2 and p1 != p2, f"free->realloc 指针不同: {p1} -> {p2}")
        http("POST", base, "/api/free", {"id": id2}, 200)

        # --- 接口列表：前端按接口显示每次申请了多少 ---
        _, lst = http("GET", base, "/api/allocations?limit=500")
        records = lst.get("records", [])
        check(len(records) >= len(tiers) + 3, f"分配列表返回 {len(records)} 条记录")
        sizes_seen = {r["requested_bytes"] for r in records}
        for s in tiers:
            check(s in sizes_seen, f"接口列表包含申请档位 {s} 字节")
        check(any(r["requested_bytes"] == 0 and r["result_kind"] == "zero_guard"
                  for r in records), "列表含 zero_guard 零字节记录")

        # --- 前端页面包含分配表与“申请字节”列 ---
        html = ""
        for attempt in range(4):
            try:
                html = urllib.request.urlopen(base + "/", timeout=20).read().decode("utf-8")
                break
            except Exception as exc:  # noqa: BLE001
                if attempt == 3:
                    check(False, f"GET / 前端页面: {exc}")
                time.sleep(0.5 * (attempt + 1))
        check("alloc_records" in html or "分配表" in html, "前端包含分配表标题/语义")
        check("申请字节" in html, "前端包含“申请字节”列（按接口显示每次申请量）")
        check("/api/allocations" in html, "前端调用 /api/allocations 拉取记录")

        # --- 直接核对 SQLite 分配表 ---
        con = sqlite3.connect(db_path)
        con.row_factory = sqlite3.Row
        rows = con.execute("SELECT requested_bytes, result_kind, status FROM alloc_records").fetchall()
        check(len(rows) >= len(tiers) + 3, f"SQLite alloc_records 落库 {len(rows)} 行")
        db_sizes = {r["requested_bytes"] for r in rows}
        for s in tiers:
            check(s in db_sizes, f"DB 分配表包含 {s} 字节记录")
        n_zero = con.execute("SELECT COUNT(*) FROM alloc_records WHERE requested_bytes=0").fetchone()[0]
        check(n_zero >= 2, f"DB 中零字节记录数 {n_zero} >= 2")
        n_64 = con.execute("SELECT COUNT(*) FROM alloc_records WHERE requested_bytes=67108864").fetchone()[0]
        check(n_64 >= 1, "DB 中存在 64MiB 分配记录")
        freed_ok = con.execute(
            "SELECT COUNT(*) FROM alloc_records WHERE status='freed'").fetchone()[0]
        check(freed_ok >= len(tiers), f"DB 中已释放记录 {freed_ok} >= 档位数量")
        con.close()

        _, stats = http("GET", base, "/api/stats")
        check(stats.get("ok") and stats["core"]["alloc_count"] > 0,
              f"/api/stats 核心计数 {stats.get('core')}")

    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=10)
        log_f.close()

    if FAILURES:
        print(f"\nE2E RESULT FAIL: {len(FAILURES)} 项失败；服务日志: {log_path}")
        print("---- server log tail ----")
        try:
            print("\n".join(Path(log_path).read_text(errors="replace").splitlines()[-40:]))
        except OSError:
            pass
        return 1
    print(f"\nE2E RESULT PASS  (HTTP + SQLite 分配表 + 前端 + C 核心全链路；日志 {log_path})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
