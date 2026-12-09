#!/usr/bin/env python3 -I
"""
请求耗时的只读 HTTP 接口 + 前端（仅标准库）。

路由：
  GET /api/requests?limit=N   逐笔耗时（前端按接口显示每笔）
  GET /api/batches            定时任务按批汇总的结果
  GET /api/stats              库内总览
  GET /                       前端页面

每笔的耗时只认 requests.elapsed_ns（64 位整数，SQLite INTEGER 原样传出），
本接口不做任何单位换算；前端负责把它显示成「秒 / 毫秒 / 微秒 / 纳秒」。
"""
import json
import os
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import sqlite3

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DB_PATH = os.environ.get("TIMEOUT_DB", os.path.join(ROOT, "artifacts", "timeout.db"))
PORT = int(os.environ.get("TIMEOUT_PORT", "8090"))


def db_query(sql, args=()):
    con = sqlite3.connect(DB_PATH)
    con.row_factory = sqlite3.Row
    try:
        return [dict(r) for r in con.execute(sql, args).fetchall()]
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
        path, _, query = self.path.partition("?")
        try:
            if path == "/api/requests":
                limit = 100
                for part in query.split("&"):
                    if part.startswith("limit="):
                        limit = max(1, min(500, int(part[6:])))
                self._send(200, db_query(
                    "SELECT request_id, start_sec, start_nsec, end_sec, end_nsec,"
                    " elapsed_ns, budget_ms, verdict, created_at"
                    " FROM requests ORDER BY request_id DESC LIMIT ?", (limit,)))
            elif path == "/api/batches":
                self._send(200, db_query(
                    "SELECT * FROM request_stats ORDER BY batch_id DESC LIMIT 200"))
            elif path == "/api/stats":
                rows = db_query(
                    "SELECT COUNT(*) AS n_requests,"
                    " SUM(verdict='exceeded') AS n_exceeded,"
                    " SUM(verdict='invalid') AS n_invalid,"
                    " MIN(elapsed_ns) AS min_ns, MAX(elapsed_ns) AS max_ns,"
                    " (SELECT COUNT(*) FROM request_stats) AS n_batches"
                    " FROM requests")
                self._send(200, rows[0] if rows else {})
            elif path == "/":
                page = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                    "index.html")
                with open(page, "rb") as fh:
                    self._send(200, fh.read(), "text/html; charset=utf-8")
            else:
                self._send(404, {"error": "not found"})
        except Exception as exc:  # noqa: BLE001
            self._send(500, {"error": str(exc)})

    def log_message(self, fmt, *args):
        sys.stderr.write("[timeout-api] " + fmt % args + "\n")


if __name__ == "__main__":
    if not os.path.exists(DB_PATH):
        sys.exit(f"database not found: {DB_PATH} (run: make -f timeout.mk ingest)")
    srv = ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    print(f"timeout-api on http://127.0.0.1:{PORT} (db={DB_PATH})")
    srv.serve_forever()
