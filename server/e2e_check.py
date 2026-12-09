#!/usr/bin/env python3
"""ptrmove 服务端 E2E 验收：真实启动 server.py（HTTP + SQLite + C 共享库），
按工单八条标准做端到端断言，并直接核对数据库偏移表。

用法：python3 server/e2e_check.py [--host 127.0.0.1] [--port 0]
      [--lib build/libptrmove.so] [--db /tmp/.../offset.db]
退出码 0 全部通过，非 0 有失败。
"""

from __future__ import annotations

import argparse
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

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from dataset import elem_bytes, make_dataset  # noqa: E402


def free_port(host: str) -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind((host, 0))
        return s.getsockname()[1]


def http_request(base: str, method: str, path: str, body=None, timeout=30):
    url = base + path
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            return resp.status, dict(resp.headers), json.loads(raw) if raw else {}
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            parsed = json.loads(raw)
        except json.JSONDecodeError:
            parsed = {"raw": raw}
        return e.code, dict(e.headers), parsed


def wait_health(base: str, timeout: float = 40.0) -> dict:
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            status, _, data = http_request(base, "GET", "/api/health", timeout=5)
            if status == 200 and data.get("ok"):
                return data
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(0.4)
    raise RuntimeError(f"server did not become healthy: {last}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=0)
    ap.add_argument("--lib", default=os.path.join(ROOT, "build", "libptrmove.so"))
    ap.add_argument("--db", default="")
    args = ap.parse_args()

    chk_n = 0
    failures = []

    def check(cond: bool, msg: str):
        nonlocal chk_n
        chk_n += 1
        if cond:
            print(f"  ok   {msg}")
        else:
            failures.append(msg)
            print(f"  FAIL {msg}")

    # 确保 C 共享库已构建。
    if not os.path.exists(args.lib):
        print(f"[e2e] {args.lib} missing -> make libptrmove")
        subprocess.run(["make", "-C", ROOT, "libptrmove"], check=True)

    workdir = tempfile.mkdtemp(prefix="ptrmove-e2e-")
    db_path = args.db or os.path.join(workdir, "offset.db")
    log_path = os.path.join(workdir, "server.log")
    port = args.port or free_port(args.host)
    base = f"http://{args.host}:{port}"

    log_fh = open(log_path, "wb")
    proc = subprocess.Popen(
        [sys.executable, os.path.join(HERE, "server.py"),
         "--host", args.host, "--port", str(port),
         "--db", db_path, "--lib", args.lib,
         "--web", os.path.join(HERE, "web")],
        cwd=ROOT, stdout=log_fh, stderr=subprocess.STDOUT,
    )
    try:
        print(f"[e2e] starting server {base} db={db_path} log={log_path}")
        health = wait_health(base)
        check(os.path.basename(health["core_lib"]) == "libptrmove.so",
              f"health 显示 C 核心库 {health.get('core_lib')}")
        check(abs(health.get("gate_ns_per_move", 0) - 5.0) < 1e-9,
              "health 声明 5ns 闸门")

        # 前端页面
        with urllib.request.urlopen(base + "/", timeout=10) as resp:
            html = resp.read().decode("utf-8")
        check(resp.status == 200 and "指针偏移读路径" in html, "GET / 返回前端页面")
        check('id="position-formula"' in html, "前端含位置公式展示节点 position-formula")
        check("/api/offset-records" in html, "前端按 /api/offset-records 拉取偏移表")

        def create_ds(name, w, n):
            st, _, d = http_request(base, "POST", "/api/datasets",
                                    {"name": name, "elem_width": w, "n_elems": n},
                                    timeout=120)
            check(st in (200, 201) and d.get("ok"), f"创建数据集 {name} w={w} n={n} -> {st}")
            return d

        def read(name, start, steps, timeout=60):
            st, hdrs, d = http_request(
                base, "POST", "/api/reads",
                {"dataset": name, "start_pos": start, "steps": steps}, timeout=timeout)
            return st, hdrs, d

        # ---- 工单标志性例子：int w=4 N=3 -> 12 字节，值 3；char w=1 N=3 -> 3 ----
        print("[e2e] 标志性例子（验收 1/4）")
        create_ds("w4", 4, 20000)
        create_ds("w1", 1, 20000)
        st, hdrs, d = read("w4", 0, 3)
        check(st == 200 and d.get("position") == 12,
              f"int(w=4) 移 3 步位置=12（got {d.get('position')}）")
        check(d.get("value_hex") == "03000000" and d.get("value_int") == 3,
              f"int 第 3 元素读数=3（hex={d.get('value_hex')}）")
        check(hdrs.get("X-Offset-Core", "").startswith("libptrmove.so"),
              "读路径响应头标明使用 C 偏移核心")
        st, _, d = read("w1", 0, 3)
        check(st == 200 and d.get("position") == 3,
              f"char(w=1) 移 3 步位置=3（got {d.get('position')}）")
        check(d.get("value_hex") == "03" and d.get("value_int") == 3,
              f"char 第 3 元素读数=3（hex={d.get('value_hex')}）")

        # ---- 验收 2：N=0 不移动（含非零起点） ----
        print("[e2e] 零步与起点不变性（验收 2/3）")
        st, _, d = read("w4", 0, 0)
        check(st == 200 and d["position"] == 0 and d["value_hex"] == "00000000",
              "w4 N=0 start=0 位置 0 且读到元素 0")
        st, _, d = read("w4", 100, 0)
        check(st == 200 and d["position"] == 100, "w4 N=0 start=100 位置=起点 100")
        oracle = make_dataset("w4-local", 4, 20000)
        check(d["value_hex"] == oracle.slice_at(100, 0).hex(),
              "start=100 N=0 的读数等于缓冲字节 100 处内容")

        # ---- 验收 3/4：宽度 1..32 全档 + 多步 + 多起点，逐字节 oracle ----
        print("[e2e] 宽度 1..32 分档与读回一致性（验收 3/4/7）")
        for w in range(1, 33):
            name = f"allw{w}"
            create_ds(name, w, 4096)
            for n in (0, 1, 2, 3, 64, 1000, 4095):
                st, _, d = read(name, 0, n)
                want = elem_bytes(n, w).hex()
                check(st == 200 and d.get("position") == n * w
                      and d.get("value_hex") == want,
                      f"w={w:2d} n={n:4d} 位置={n*w:5d} 且读数匹配")
            for start in (16, 37):
                n = 123
                st, _, d = read(name, start, n)
                local = make_dataset(f"local{w}", w, 4096)
                want = local.slice_at(start, n).hex()
                check(st == 200 and d.get("position") == start + n * w
                      and d.get("value_hex") == want,
                      f"w={w:2d} start={start} n={n} 起点不变性+原始字节一致")

        # ---- 验收 6：一百万步（w=4 与 w=32） ----
        print("[e2e] 连续一百万步（验收 6）")
        create_ds("big4", 4, 1_000_001)
        st, _, d = read("big4", 0, 1_000_000, timeout=120)
        check(st == 200 and d.get("position") == 4_000_000,
              f"w4 N=1,000,000 位置=4,000,000（got {d.get('position')}）")
        check(d.get("value_hex") == elem_bytes(1_000_000, 4).hex()
              and d.get("value_int") == 1_000_000,
              "百万步落点读到第 1,000,000 个 int 元素")
        st, _, d = read("big4", 0, 999_999)
        check(d.get("value_int") == 999_999 and d.get("position") == 3_999_996,
              "第 999,999 步位置与值正确")
        create_ds("big32", 32, 1_000_001)
        st, _, d = read("big32", 0, 1_000_000, timeout=180)
        check(st == 200 and d.get("position") == 32_000_000,
              f"w32 N=1,000,000 位置=32,000,000（got {d.get('position')}）")
        check(d.get("value_hex") == elem_bytes(1_000_000, 32).hex()
              and len(d.get("value_hex", "")) == 64,
              "宽度 32 百万步落点 32 字节逐字节正确")

        # ---- 越界请求必须被干净拒绝并落 rejected 记录（无静默错读） ----
        print("[e2e] 越界与非法请求")
        st, _, d = read("w4", 0, 20000)  # 数据集只有 20000 元素，合法步 0..19999
        check(st == 400 and d.get("ok") is False,
              f"越界读取返回 400（got {st} {d.get('error')}）")
        st, _, d = http_request(base, "POST", "/api/datasets",
                                {"name": "badw", "elem_width": 64, "n_elems": 10})
        check(st == 400, "宽度 64 被拒绝（超出 1..32）")
        st, _, d = read("missing-ds", 0, 1)
        check(st == 404, "未知数据集返回 404")

        # ---- 前端接口：偏移表查询 ----
        st, _, d = http_request(base, "GET", "/api/offset-records?limit=1000")
        check(st == 200 and d.get("ok") and len(d.get("records", [])) > 100,
              f"GET /api/offset-records 返回记录（{len(d.get('records', []))} 条）")
        st, _, d2 = http_request(base, "GET", "/api/offset_table?limit=5")
        check(st == 200 and len(d2.get("records", [])) == 5,
              "别名 /api/offset_table 可用")

        # ---- 直接核对 SQLite 偏移表 ----
        print("[e2e] 直接核对数据库偏移表")
        conn = sqlite3.connect(db_path)
        conn.row_factory = sqlite3.Row
        cols = {r[1] for r in conn.execute("PRAGMA table_info(offset_records)")}
        need = {"id", "ts", "dataset", "start_pos", "elem_width", "steps",
                "position", "value_hex", "status"}
        check(need <= cols, f"offset_records 表含必要列（缺 {need - cols}）")
        total = conn.execute("SELECT COUNT(*) c FROM offset_records").fetchone()["c"]
        ok_n = conn.execute(
            "SELECT COUNT(*) c FROM offset_records WHERE status='ok'").fetchone()["c"]
        bad_n = conn.execute(
            "SELECT COUNT(*) c FROM offset_records WHERE status!='ok'").fetchone()["c"]
        check(total >= chk_n - 60 and ok_n > 150,
              f"偏移表持久化每次读取 total={total} ok={ok_n} rejected={bad_n}")
        row12 = conn.execute(
            "SELECT * FROM offset_records WHERE dataset='w4' AND steps=3 "
            "AND start_pos=0 AND status='ok' ORDER BY id DESC LIMIT 1").fetchone()
        check(row12 is not None and row12["position"] == 12
              and row12["elem_width"] == 4 and row12["value_hex"] == "03000000",
              "数据库中 w4/N3 记录 position=12 且值正确")
        row3 = conn.execute(
            "SELECT * FROM offset_records WHERE dataset='w1' AND steps=3 "
            "AND start_pos=0 AND status='ok' ORDER BY id DESC LIMIT 1").fetchone()
        check(row3 is not None and row3["position"] == 3
              and row3["value_hex"] == "03",
              "数据库中 w1/N3 记录 position=3 且值正确")
        rej = conn.execute(
            "SELECT COUNT(*) c FROM offset_records WHERE status='out_of_range' "
            "AND dataset='w4'").fetchone()["c"]
        check(rej >= 1, "越界读取也在偏移表留了 out_of_range 记录")
        view = conn.execute(
            "SELECT COUNT(*) c FROM offset_table").fetchone()["c"]
        check(view == total, "偏移表视图 offset_table 与表行数一致")
        ds_rows = conn.execute("SELECT COUNT(*) c FROM datasets").fetchone()["c"]
        check(ds_rows >= 32, f"datasets 表登记了 {ds_rows} 个数据集")
        conn.close()

    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
        log_fh.close()

    print("\n" + "=" * 64)
    if failures:
        print(f"PTRMOVE E2E: FAILED  checks={chk_n} failures={len(failures)}")
        print("---- server log tail ----")
        try:
            with open(log_path, "rb") as fh:
                tail = fh.read()[-6000:].decode("utf-8", "replace")
            print(tail)
        except OSError:
            pass
        for m in failures:
            print("  -", m)
        return 1
    print(f"PTRMOVE E2E: ALL PASSED  checks={chk_n}")
    print(f"[e2e] artifacts: {workdir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
