#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
demo_client.py —— 对运行中的 fd_server 做端到端验收：
通过 HTTP 接口完整复现“双重关闭 + 描述符复用”事故序列，核对八条指标在
服务端/数据库/接口层的表现，并直接查 SQLite 描述符表留证。
用法：python3 -I server/demo_client.py --base-url http://127.0.0.1:PORT \
        --dir <demo-files-dir> --db <fd_descriptors.db>
"""
from __future__ import annotations

import argparse
import json
import sqlite3
import sys
import urllib.error
import urllib.request


class Client:
    def __init__(self, base: str):
        self.base = base.rstrip("/")
        self.fails = 0
        self.steps = 0

    def call(self, method: str, path: str, body: dict | None = None,
             expect_status: int | None = None):
        data = None if body is None else json.dumps(body, ensure_ascii=False).encode("utf-8")
        req = urllib.request.Request(
            self.base + path, data=data, method=method,
            headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=10) as resp:
                status = resp.status
                payload = json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            status = e.code
            payload = json.loads(e.read().decode("utf-8"))
        if expect_status is not None and status != expect_status:
            self.check(False, f"{method} {path} HTTP {status}!={expect_status} body={payload}")
        return status, payload

    def check(self, cond: bool, what: str):
        self.steps += 1
        mark = "PASS" if cond else "FAIL"
        print(f"  [{mark}] {what}")
        if not cond:
            self.fails += 1


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--base-url", required=True)
    ap.add_argument("--dir", required=True)
    ap.add_argument("--db", required=True)
    args = ap.parse_args()

    import os
    os.makedirs(args.dir, exist_ok=True)
    path_a = os.path.join(args.dir, "A.dat")
    path_b = os.path.join(args.dir, "B.dat")
    content_a = "A-file-content-0123456789\n"
    content_b = "B-file-content-ABCDEFGHIJ\n"
    marker = "MARKER-WROTE-B "
    with open(path_a, "w", encoding="utf-8") as f:
        f.write(content_a)
    with open(path_b, "w", encoding="utf-8") as f:
        f.write(content_b)

    c = Client(args.base_url)
    print(f"demo_client: target={args.base_url} dir={args.dir} db={args.db}")

    st, health = c.call("GET", "/api/health")
    c.check(st == 200 and health.get("ok") is True, "health check")

    # 指标 1/3 的服务端复现：A 开 -> 关一次 -> B 在两次关之间打开并复用槽位
    st, a = c.call("POST", "/api/open", {"path": path_a, "owner": "demo-A"}, 200)
    c.check(a.get("ok") and a.get("slot") == 6536 or a.get("slot", 0) >= 1,
            f"open A via API handle={a.get('handle_hex')} slot={a.get('slot')} gen={a.get('generation')}")
    hA = a["handle"]; slotA = a["slot"]; genA = a["generation"]

    st, c1 = c.call("POST", "/api/close", {"handle": hA}, 200)
    c.check(c1.get("ok") is True, "first close A succeeds")

    st, b = c.call("POST", "/api/open", {"path": path_b, "owner": "demo-B"}, 200)
    hB = b["handle"]
    c.check(b.get("ok") and b["slot"] == slotA and b["generation"] == genA + 1,
            f"B reuses A slot={b.get('slot')} and generation advances "
            f"{genA}->{b.get('generation')}")

    # 多余的第二次关闭：接口必须返回 409 + EBADF，且 B 不受影响
    st, c2 = c.call("POST", "/api/close", {"handle": hA}, 409)
    c.check((not c2.get("ok")) and c2.get("errno") == 9,
            f"second close of A rejected over API: HTTP409 errno={c2.get('errno')} {c2.get('error')}")

    # 指标 2：已关闭的 A 句柄不能读
    st, rd_dead = c.call("POST", "/api/read", {"handle": hA, "n": 16}, 409)
    c.check((not rd_dead.get("ok")) and rd_dead.get("errno") == 9,
            "read on closed A handle rejected EBADF")

    # 指标 3：经 B 的读写路径写入 marker 并读回
    st, w = c.call("POST", "/api/write",
                   {"handle": hB, "text": marker, "offset": 0}, 200)
    c.check(w.get("written") == len(marker.encode()), f"write marker via B written={w.get('written')}")
    st, rd = c.call("POST", "/api/read", {"handle": hB, "n": 64, "offset": 0}, 200)
    c.check(rd.get("text", "").startswith(marker), f"read back via B: {rd.get('text', '')[:20]!r}")

    # 磁盘级核对：A 原样，marker 落在 B
    disk_a = open(path_a, encoding="utf-8").read()
    disk_b = open(path_b, encoding="utf-8").read()
    c.check(disk_a == content_a, "disk A untouched after stale close")
    c.check(disk_b.startswith(marker) and
            disk_b[len(marker):] == content_b[len(marker):],
            "marker landed in B and B tail intact (no cross-file damage)")

    # 指标 4：关闭从未打开的句柄
    st, cg = c.call("POST", "/api/close", {"handle": 123456789}, 409)
    c.check((not cg.get("ok")) and cg.get("errno") == 9,
            f"close never-opened handle rejected: {cg.get('error')}")
    st, ci = c.call("POST", "/api/close", {"handle": 0}, 409)
    c.check((not ci.get("ok")), "close FDH_INVALID(0) rejected")

    # B 正常关闭 + 重复关闭
    st, cb = c.call("POST", "/api/close", {"handle": hB}, 200)
    c.check(cb.get("ok") is True, "close B once succeeds")
    st, cb2 = c.call("POST", "/api/close", {"handle": hB}, 409)
    c.check((not cb2.get("ok")) and cb2.get("errno") == 9, "double close B rejected")

    # 状态接口与前端页面
    st, state = c.call("GET", "/api/state")
    c.check(st == 200 and state.get("live") == 0,
            f"/api/state live={state.get('live')} opens={state.get('opens')} "
            f"closes={state.get('closes')} rejected={state.get('rejected_closes')}")
    with urllib.request.urlopen(args.base_url + "/", timeout=10) as resp:
        html = resp.read().decode("utf-8")
        c.check(resp.status == 200 and "描述符" in html and "fd" in html.lower(),
                "frontend index.html served")

    # 数据库核对：描述符表有 A/B 记录且状态正确；关闭日志含被拒记录
    conn = sqlite3.connect(args.db)
    conn.row_factory = sqlite3.Row
    desc = [dict(r) for r in conn.execute(
        "SELECT path,status,handle,slot,generation,close_errno FROM fd_descriptor "
        "WHERE path IN (?,?) ORDER BY id", (path_a, path_b))]
    logs = [dict(r) for r in conn.execute(
        "SELECT handle,accepted,rc,errno,detail FROM fd_close_log ORDER BY id")]
    conn.close()
    a_row = next((r for r in desc if r["path"] == path_a), None)
    b_row = next((r for r in desc if r["path"] == path_b), None)
    c.check(a_row is not None and a_row["status"] == "closed",
            f"DB fd_descriptor A row status={a_row and a_row['status']}")
    c.check(b_row is not None and b_row["status"] == "closed",
            f"DB fd_descriptor B row status={b_row and b_row['status']}")
    rejected = [r for r in logs if r["accepted"] == 0 and r["errno"] == 9]
    accepted = [r for r in logs if r["accepted"] == 1]
    c.check(len(rejected) >= 4,
            f"DB fd_close_log rejected EBADF records={len(rejected)} (>=4: A stale, "
            f"ghost, invalid0, B double)")
    c.check(len(accepted) >= 2, f"DB fd_close_log accepted close records={len(accepted)}")
    print("  --- fd_descriptor rows ---")
    for r in desc:
        print("   ", json.dumps(r, ensure_ascii=False))
    print(f"  --- fd_close_log: {len(logs)} rows, rejected={len(rejected)}, accepted={len(accepted)} ---")

    print(f"demo_client: steps={c.steps} failures={c.fails}")
    return 1 if c.fails else 0


if __name__ == "__main__":
    sys.exit(main())
