#!/usr/bin/env python3 -I
"""
动态数组验收结果的只读 HTTP 接口（仅用标准库）。

路由：
  GET /api/array          数组长度/容量/扩容次数（前端按接口显示数组长度）
  GET /api/growth         扩容表：每次 realloc 搬家一行
  GET /api/results        四份验收结果的摘要
  GET /                   前端页面
"""
import json
import os
import sqlite3
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DB_PATH = os.environ.get("VEC_DB", os.path.join(ROOT, "artifacts", "vec.db"))
ART_DIR = os.path.join(ROOT, "artifacts", "results")
PORT = int(os.environ.get("VEC_PORT", "8080"))

RESULT_FILES = {
    "readback": "01_readback.log",
    "allocfail": "02_allocfail.log",
    "cache": "03_cache.log",
    "perf": "04_perf.log",
    "stress": "05_stress.log",
}


def db_query(sql, args=()):
    con = sqlite3.connect(DB_PATH)
    con.row_factory = sqlite3.Row
    try:
        rows = con.execute(sql, args).fetchall()
        return [dict(r) for r in rows]
    finally:
        con.close()


class Handler(BaseHTTPRequestHandler):
    def _send(self, code, body, ctype="application/json; charset=utf-8"):
        data = body if isinstance(body, bytes) else json.dumps(
            body, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        try:
            if path == "/api/array":
                rows = db_query(
                    "SELECT array_len, array_cap, grow_count, p99_ns, note,"
                    " created_at FROM vec_run ORDER BY run_id DESC LIMIT 1")
                if not rows:
                    self._send(404, {"error": "no run ingested"}); return
                self._send(200, rows[0])
            elif path == "/api/growth":
                self._send(200, db_query(
                    "SELECT grow_seq, old_cap, new_cap, elements_at_move,"
                    " created_at FROM vec_growth ORDER BY grow_seq"))
            elif path == "/api/results":
                out = {}
                for key, fname in RESULT_FILES.items():
                    fp = os.path.join(ART_DIR, fname)
                    out[key] = open(fp, encoding="utf-8").read().strip() \
                        if os.path.exists(fp) else None
                self._send(200, out)
            elif path == "/":
                page = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                    "index.html")
                self._send(200, open(page, "rb").read(), "text/html; charset=utf-8")
            else:
                self._send(404, {"error": "not found"})
        except Exception as exc:  # noqa: BLE001
            self._send(500, {"error": str(exc)})

    def log_message(self, fmt, *args):
        sys.stderr.write("[vec-api] " + fmt % args + "\n")


if __name__ == "__main__":
    if not os.path.exists(DB_PATH):
        sys.exit(f"database not found: {DB_PATH} (run: make -f vec.mk ingest)")
    srv = ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    print(f"vec-api on http://127.0.0.1:{PORT} (db={DB_PATH})")
    srv.serve_forever()
