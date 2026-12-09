#!/usr/bin/env python3
"""
stackret 重做后的验收服务端。

链路：压测跑在服务端 -> 六项验收结果逐行落 SQLite 响应表
      -> HTTP 接口按 run_id/优化档/检查项取回内容（前端取数）。

只用标准库（http.server + sqlite3），无外部依赖。
库文件：artifacts/acceptance/stackret_accept.db

接口：
  GET /health                              健康检查
  GET /runs                                历次压测
  GET /results?run_id=&opt=&check=         按轮次/优化档/检查项取回
  GET /consistency?run_id=                 O0/O2 一致性（不同就露）
  POST /run                                触发一轮：两档各构建并跑一遍
"""
import json
import os
import re
import sqlite3
import subprocess
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ART_DIR = os.path.join(ROOT, "artifacts", "acceptance")
DB_PATH = os.path.join(ART_DIR, "stackret_accept.db")

# 六项验收：四份核心检查 + 全部调用点形态 + 响应路径的生产者
CHECKS = [
    ("liveness",  "test_stackret_liveness",  "返回之后的存活性（含一百万次调用）"),
    ("pairing",   "test_stackret_pairing",   "分配与释放的配对"),
    ("segment",   "test_stackret_segment",   "地址归属的段检查（绝不落在栈帧）"),
    ("latency",   "test_stackret_latency",   "单次拼装的分位数（响应路径 P99<=50ns）"),
    ("callsites", "test_stackret",           "八个调用点形态功能回归"),
    ("responses", "test_stackret_responses", "响应路径 16..4096 各档拼装与释放"),
]
OPT_LEVELS = ["O0", "O2"]
BUDGET_NS = 50.0

SCHEMA = """
CREATE TABLE IF NOT EXISTS response_table (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id        TEXT NOT NULL,
    opt_level     TEXT NOT NULL,
    check_name    TEXT NOT NULL,
    check_desc    TEXT NOT NULL,
    exit_code     INTEGER NOT NULL,
    verdict       TEXT NOT NULL,
    p99_ns_n16    REAL,
    p99_ns_n64    REAL,
    p99_ns_n4096  REAL,
    budget_ns     REAL,
    output        TEXT NOT NULL,
    measured_at   TEXT NOT NULL DEFAULT (datetime('now'))
);

CREATE TABLE IF NOT EXISTS response_rows (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id        TEXT NOT NULL,
    opt_level     TEXT NOT NULL,
    n_bytes       INTEGER NOT NULL,
    used_len      INTEGER NOT NULL,
    fnv64         TEXT NOT NULL,
    head          TEXT NOT NULL,
    tail          TEXT NOT NULL,
    full_text     TEXT,
    measured_at   TEXT NOT NULL DEFAULT (datetime('now'))
);
"""


def db_connect():
    os.makedirs(ART_DIR, exist_ok=True)
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    conn.executescript(SCHEMA)
    return conn


def exe_for(opt, binary):
    return os.path.join(ROOT, "build", "plain", opt, binary)


def build_all():
    """两档优化各自构建全部验收程序。"""
    # 按档位分两次调用 make，避免同一个 make 里两档目标互相覆盖
    for opt in OPT_LEVELS:
        cmd = ["make", "-C", ROOT, f"OPT={opt}"] + \
              [f"build/plain/{opt}/{c[1]}" for c in CHECKS]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            raise RuntimeError(f"build failed for OPT={opt}:\n{proc.stderr[-2000:]}")


LAT_RE = re.compile(
    r"LATENCY RESULT p99_ns_n16=([\d.]+) p99_ns_n64=([\d.]+) "
    r"p99_ns_n4096=([\d.]+) budget_ns=([\d.]+) verdict=(\w+)")
RESP_RE = re.compile(
    r"RESPONSE n=(\d+) len=(\d+) fnv64=([0-9a-f]+) head=(.*?) tail=(\S+)(?: full=(.*))?")


def parse_responses(output):
    rows = []
    for line in output.splitlines():
        m = RESP_RE.match(line)
        if not m:
            continue
        rows.append({
            "n_bytes": int(m.group(1)),
            "used_len": int(m.group(2)),
            "fnv64": m.group(3),
            "head": m.group(4),
            "tail": m.group(5),
            "full": m.group(6),
        })
    return rows


def run_one_round(run_id):
    """一轮压测：开优化(O2)和不带优化(O0)各跑一次，结果逐行落库。"""
    conn = db_connect()
    rows = []
    for opt in OPT_LEVELS:
        for name, binary, desc in CHECKS:
            exe = exe_for(opt, binary)
            t0 = time.perf_counter()
            proc = subprocess.run([exe], capture_output=True, text=True, timeout=180)
            wall_ms = (time.perf_counter() - t0) * 1000.0
            output = proc.stdout + (proc.stderr or "")
            rc = proc.returncode

            p16 = p64 = p4096 = None
            if name == "latency":
                m = LAT_RE.search(output)
                if m:
                    p16, p64, p4096, budget, lv = (
                        float(m.group(1)), float(m.group(2)),
                        float(m.group(3)), float(m.group(4)), m.group(5))
                    verdict = lv
                else:
                    verdict = "FAIL"
            else:
                verdict = "PASS" if rc == 0 else "FAIL"

            conn.execute(
                """INSERT INTO response_table
                   (run_id, opt_level, check_name, check_desc, exit_code,
                    verdict, p99_ns_n16, p99_ns_n64, p99_ns_n4096, budget_ns, output)
                   VALUES (?,?,?,?,?,?,?,?,?,?,?)""",
                (run_id, opt, name, desc, rc, verdict, p16, p64, p4096,
                 BUDGET_NS if name == "latency" else None, output),
            )
            if name == "responses":
                for r in parse_responses(output):
                    conn.execute(
                        """INSERT INTO response_rows
                           (run_id, opt_level, n_bytes, used_len, fnv64,
                            head, tail, full_text)
                           VALUES (?,?,?,?,?,?,?,?)""",
                        (run_id, opt, r["n_bytes"], r["used_len"], r["fnv64"],
                         r["head"], r["tail"], r["full"]),
                    )
            rows.append({
                "opt": opt, "check": name, "rc": rc, "verdict": verdict,
                "p99_ns_n16": p16, "p99_ns_n64": p64, "p99_ns_n4096": p4096,
                "wall_ms": round(wall_ms, 2),
            })
    conn.commit()
    conn.close()
    return rows


def cross_opt_consistency(run_id):
    """两档结果不同就露。

    一致性的含义是可观察行为一致：verdict 相同、退出码相同、功能判定行
    相同、响应内容（每档长度/指纹/头尾）逐行相同、延迟都在预算内。
    O0/O2 的周期数本就不同（指令密度差异），P99 数值差仅作信息项；
    任何一项超预算或 verdict 翻转才算真差异。
    """
    conn = db_connect()
    cur = conn.execute(
        """SELECT check_name, opt_level, verdict, exit_code,
                  p99_ns_n16, p99_ns_n64, p99_ns_n4096, budget_ns, output
           FROM response_table WHERE run_id=? ORDER BY check_name, opt_level""",
        (run_id,))
    grouped = {}
    for r in cur.fetchall():
        grouped.setdefault(r["check_name"], {})[r["opt_level"]] = dict(r)
    diffs, notes = [], []
    for name, pair in sorted(grouped.items()):
        if "O0" not in pair or "O2" not in pair:
            diffs.append({"check": name, "issue": "missing opt level"})
            continue
        a, b = pair["O0"], pair["O2"]
        if a["verdict"] != b["verdict"] or a["exit_code"] != b["exit_code"]:
            diffs.append({"check": name,
                          "issue": f"verdict/rc {a['verdict']}({a['exit_code']}) "
                                   f"!= {b['verdict']}({b['exit_code']})"})
        if name == "latency":
            # 预算形状：n16/n64 硬性，n4096 仅记录
            if a["verdict"] == "PASS" and b["verdict"] == "PASS":
                for key in ("p99_ns_n16", "p99_ns_n64"):
                    va, vb = a[key], b[key]
                    if va > BUDGET_NS or vb > BUDGET_NS:
                        diffs.append({"check": name,
                                      "issue": f"{key} exceeds budget: "
                                               f"O0={va:.2f} O2={vb:.2f} > {BUDGET_NS:.0f}"})
        else:
            def verdicts(text):
                return sorted(
                    line for line in text.splitlines()
                    if any(k in line for k in
                           ("PASS", "FAIL", "SKIP", "LIVENESS:", "PAIRING:", "SEGMENT:", "LATENCY:"))
                    and "0x" not in line)
            if verdicts(a["output"]) != verdicts(b["output"]):
                diffs.append({"check": name,
                              "issue": "functional verdict lines differ"})

    # 响应行逐行比对：长度 + 内容指纹 + 头尾必须完全一致
    cur = conn.execute(
        """SELECT opt_level, n_bytes, used_len, fnv64, head, tail, full_text
           FROM response_rows WHERE run_id=? ORDER BY n_bytes, opt_level""",
        (run_id,))
    by_n = {}
    for r in cur.fetchall():
        by_n.setdefault(r["n_bytes"], {})[r["opt_level"]] = dict(r)
    for n, pair in sorted(by_n.items()):
        if "O0" not in pair or "O2" not in pair:
            diffs.append({"check": "responses", "issue": f"n={n} missing opt level"})
            continue
        a, b = pair["O0"], pair["O2"]
        for key in ("used_len", "fnv64", "head", "tail", "full_text"):
            if a[key] != b[key]:
                diffs.append({"check": "responses",
                              "issue": f"n={n} {key}: O0={a[key]!r} != O2={b[key]!r}"})
    conn.close()
    return diffs, notes


class Handler(BaseHTTPRequestHandler):
    def _send(self, code, payload):
        body = json.dumps(payload, ensure_ascii=False, indent=2).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        parsed = urlparse(self.path)
        q = parse_qs(parsed.query)
        conn = db_connect()
        if parsed.path == "/health":
            self._send(200, {"status": "ok", "db": DB_PATH})
        elif parsed.path == "/runs":
            rows = conn.execute(
                "SELECT run_id, MAX(measured_at) AS measured_at, MAX(id) AS last_id "
                "FROM response_table GROUP BY run_id ORDER BY last_id DESC LIMIT 20").fetchall()
            self._send(200, [dict(r) for r in rows])
        elif parsed.path == "/results":
            sql = "SELECT * FROM response_table WHERE 1=1"
            args = []
            for key, col in (("run_id", "run_id"), ("opt", "opt_level"),
                             ("check", "check_name")):
                if key in q:
                    sql += f" AND {col}=?"; args.append(q[key][0])
            sql += " ORDER BY id DESC LIMIT 200"
            self._send(200, [dict(r) for r in conn.execute(sql, args).fetchall()])
        elif parsed.path == "/responses":
            sql = "SELECT * FROM response_rows WHERE run_id=?"
            args = [q.get("run_id", [None])[0]]
            if q.get("opt"):
                sql += " AND opt_level=?"; args.append(q["opt"][0])
            sql += " ORDER BY n_bytes"
            self._send(200, [dict(r) for r in conn.execute(sql, args).fetchall()])
        elif parsed.path == "/consistency":
            run_id = q.get("run_id", [None])[0]
            if not run_id:
                self._send(400, {"error": "run_id required"})
            else:
                diffs, notes = cross_opt_consistency(run_id)
                self._send(200, {"run_id": run_id, "diffs": diffs,
                                 "notes": notes, "consistent": len(diffs) == 0})
        else:
            self._send(404, {"error": "not found"})
        conn.close()

    def do_POST(self):
        parsed = urlparse(self.path)
        if parsed.path != "/run":
            self._send(404, {"error": "not found"}); return
        run_id = time.strftime("run-%Y%m%d-%H%M%S")
        try:
            build_all()
            rows = run_one_round(run_id)
            diffs, notes = cross_opt_consistency(run_id)
            self._send(200, {"run_id": run_id, "results": rows,
                             "cross_opt_diffs": diffs, "cross_opt_notes": notes,
                             "consistent": len(diffs) == 0})
        except Exception as exc:  # noqa: BLE001
            self._send(500, {"run_id": run_id, "error": str(exc)})

    def log_message(self, fmt, *args):
        sys.stderr.write("[acceptance] " + fmt % args + "\n")


def main():
    port = int(os.environ.get("ACCEPT_PORT", "8077"))
    server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    print(f"stackret acceptance server on http://127.0.0.1:{port} "
          f"(db={DB_PATH})", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
