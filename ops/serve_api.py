#!/usr/bin/env python3
"""运维曲线 API + 静态资源。

    GET /api/fd_series?hours=48
        -> {"capacity":192,"unit":"descriptors","points":[
              {"ts_hour":"2026-12-08T17:00Z","ts":"...","live_fds":0,
               "open_failures":0,"source":"snapshot"}, ...]}
        按 ts_hour 升序，返回最近 hours 行（默认 48）。
    GET /            -> 静态前端
    GET /<file>      -> 静态文件（仅白名单）

数据库只读打开，前端永远不掉线也不会写坏运维表。
"""
import argparse
import http.server
import json
import os
import re
import sqlite3
import sys
import urllib.parse

STATIC = {"index.html": "text/html; charset=utf-8",
          "app.js": "application/javascript; charset=utf-8",
          "styles.css": "text/css; charset=utf-8"}
HOUR_RE = re.compile(r"^\d{4}-\d{2}-\d{2}T\d{2}:00Z$")


class Handler(http.server.BaseHTTPRequestHandler):
    db = None
    www = None

    def log_message(self, fmt, *args):  # 静默访问日志，避免刷屏
        pass

    def _send(self, code, body, ctype="application/json; charset=utf-8"):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path == "/api/fd_series":
            self._series(parsed.query)
        elif parsed.path in ("/", "/index.html"):
            self._static("index.html")
        elif parsed.path.lstrip("/") in STATIC:
            self._static(parsed.path.lstrip("/"))
        else:
            self._send(404, b'{"error":"not found"}')

    def _static(self, name):
        if name not in STATIC:
            self._send(404, b'{"error":"not found"}')
            return
        path = os.path.join(self.www, name)
        try:
            with open(path, "rb") as f:
                body = f.read()
        except FileNotFoundError:
            self._send(404, b'{"error":"missing static file"}')
            return
        self._send(200, body, STATIC[name])

    def _series(self, query):
        q = urllib.parse.parse_qs(query)
        try:
            hours = int(q.get("hours", ["48"])[0])
        except ValueError:
            hours = 48
        hours = max(1, min(hours, 24 * 370))
        conn = sqlite3.connect(f"file:{self.db}?mode=ro", uri=True)
        try:
            cap = None
            rows = conn.execute(
                "SELECT ts_hour, ts, live_fds, capacity, open_failures, source "
                "FROM fd_ops ORDER BY ts_hour ASC").fetchall()
        except sqlite3.Error as e:
            self._send(500, json.dumps({"error": str(e)}).encode())
            conn.close()
            return
        conn.close()
        # 以方向一致、无缺行的序列输出；capacity 取最近一次非空
        points = []
        for r in rows:
            if r[3] is not None:
                cap = r[3]
            points.append({"ts_hour": r[0], "ts": r[1], "live_fds": r[2],
                           "open_failures": r[4], "source": r[5]})
        points = points[-hours:]
        body = json.dumps({"capacity": cap, "unit": "descriptors",
                           "points": points}, ensure_ascii=False).encode()
        self._send(200, body)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--db", required=True)
    ap.add_argument("--www", required=True)
    ap.add_argument("--port", type=int, default=8100)
    args = ap.parse_args()
    Handler.db = os.path.abspath(args.db)
    Handler.www = os.path.abspath(args.www)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"ops api on 127.0.0.1:{args.port} db={args.db}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
