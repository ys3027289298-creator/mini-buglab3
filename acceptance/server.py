#!/usr/bin/env python3
"""
stackret 重做后的验收服务端。

链路：压测脚本跑在服务端 -> 四份验收结果落 SQLite 的响应表
      -> HTTP 接口按 run_id/优化档/检查项取回内容（前端取数）。

只用标准库（http.server + sqlite3），无外部依赖。
库文件：artifacts/acceptance/stackret_accept.db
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

# 四份验收 + 调用点功能测试，分开测、分开存
CHECKS = [
    ("liveness",  "test_stackret_liveness",  "返回之后的存活性检查"),
    ("pairing",   "test_stackret_pairing",   "分配与释放的配对检查"),
    ("segment",   "test_stackret_segment",   "地址归属的段检查"),
    ("latency",   "test_stackret_latency",   "单次拼装的分位数"),
    ("callsites", "test_stackret",           "八个调用点功能回归"),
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
    p99_ns_n8     REAL,
    p99_ns_n63   REAL,
    budget_ns     REAL,
    output        TEXT NOT NULL,
    measured_at   TEXT NOT NULL DEFAULT (datetime('now'))
);
"""


def db_connect():
    os.makedirs(ART_DIR, exist_ok=True)
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    conn.executescript(SCHEMA)
    return conn


def build_all():
    """两档优化各构建一次。"""
    for opt in OPT_LEVELS:
        targets = [os.path.join("build/plain", opt, c[1]) for c in CHECKS]
        cmd = ["make", "-C", ROOT, f"OPT={opt}"] + targets
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            raise RuntimeError(f"build failed for OPT={opt}:\n{proc.stderr[-2000:]}")


def parse_latency(output):
    """从分位数测试输出抽 P99 与机器可读结论行。"""
    m = re.search(
        r"LATENCY RESULT p99_ns_n8=([\d.]+) p99_ns_n63=([\d.]+) "
        r"budget_ns=([\d.]+) verdict=(\w+)",
        output,
    )
    if not m:
        return None
    return {
        "p99_ns_n8": float(m.group(1)),
        "p99_ns_n63": float(m.group(2)),
        "budget_ns": float(m.group(3)),
        "verdict": m.group(4),
    }


def run_one_round(run_id):
    """一轮压测：开优化(O2)和不带优化(O0)各跑一次，结果逐行落库。"""
    conn = db_connect()
    rows = []
    for opt in OPT_LEVELS:
        for name, binary, desc in CHECKS:
            exe = os.path.join(ROOT, "build/plain", opt, binary)
            t0 = time.perf_counter()
            proc = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            wall_ms = (time.perf_counter() - t0) * 1000.0
            output = proc.stdout + (proc.stderr or "")
            rc = proc.returncode

            p99_8 = p99_63 = None
            if name == "latency":
                lat = parse_latency(output)
                if lat:
                    p99_8, p99_63 = lat["p99_ns_n8"], lat["p99_ns_n63"]
                    verdict = lat["verdict"]
                else:
                    verdict = "FAIL"
            else:
                verdict = "PASS" if rc == 0 else "FAIL"

            conn.execute(
                """INSERT INTO response_table
                   (run_id, opt_level, check_name, check_desc, exit_code,
                    verdict, p99_ns_n8, p99_ns_n63, budget_ns, output)
                   VALUES (?,?,?,?,?,?,?,?,?,?)""",
                (run_id, opt, name, desc, rc, verdict, p99_8, p99_63,
                 BUDGET_NS if name == "latency" else None, output),
            )
            rows.append({
                "opt": opt, "check": name, "rc": rc, "verdict": verdict,
                "p99_ns_n8": p99_8, "p99_ns_n63": p99_63,
                "wall_ms": round(wall_ms, 2),
            })
    conn.commit()
    conn.close()
    return rows


def cross_opt_consistency(run_id):
    """两档结果不同就露。

    一致性的含义是可观察行为一致：verdict 相同、延迟都在预算内、
    功能输出相同。O0/O2 的周期数本就不同（指令密度差异），P99 的
    数值差只作为信息项报告，不作为失败；任何一项超预算或 verdict
    翻转才算真差异。
    """
    conn = db_connect()
    cur = conn.execute(
        """SELECT check_name, opt_level, verdict, exit_code,
                  p99_ns_n8, p99_ns_n63, budget_ns, output
           FROM response_table WHERE run_id=? ORDER BY check_name, opt_level""",
        (run_id,),
    )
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
        if name != "latency":
            # 只比对判定行（PASS/FAIL/校验结论）；段测试输出里的栈/堆
            # 地址随构建变化，属于环境数据而非行为差异，需排除。
            def verdicts(text):
                return sorted(
                    line for line in text.splitlines()
                    if any(k in line for k in
                           ("PASS", "FAIL", "SKIP", "PAIRING:", "LIVENESS:"))
                    and "0x" not in line
                )
            if verdicts(a["output"]) != verdicts(b["output"]):
                diffs.append({"check": name,
                              "issue": "functional verdict lines differ"})
        else:
            for key in ("p99_ns_n8", "p99_ns_n63"):
                va, vb, budget = a[key], b[key], a["budget_ns"]
                if va > budget or vb > budget:
                    diffs.append({"check": name,
                                  "issue": f"{key} exceeds budget: "
                                           f"O0={va:.2f} O2={vb:.2f} > {budget:.0f}"})
                if max(va, vb) > 0 and abs(va - vb) / max(va, vb) > 0.20:
                    notes.append({"check": name,
                                  "note": f"{key} O0={va:.2f}ns vs O2={vb:.2f}ns "
                                          f"(both within {budget:.0f}ns budget; "
                                          f"expected codegen difference)"})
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
                "SELECT DISTINCT run_id, measured_at FROM response_table "
                "ORDER BY id DESC LIMIT 20").fetchall()
            self._send(200, [dict(r) for r in rows])
        elif parsed.path == "/results":
            sql = "SELECT * FROM response_table WHERE 1=1"
            args = []
            if "run_id" in q:
                sql += " AND run_id=?"; args.append(q["run_id"][0])
            if "opt" in q:
                sql += " AND opt_level=?"; args.append(q["opt"][0])
            if "check" in q:
                sql += " AND check_name=?"; args.append(q["check"][0])
            sql += " ORDER BY id DESC LIMIT 200"
            rows = conn.execute(sql, args).fetchall()
            self._send(200, [dict(r) for r in rows])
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
