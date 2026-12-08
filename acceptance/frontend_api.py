#!/usr/bin/env python3
"""frontend_api.py —— 前端按接口显示版本的只读 API。

读取服务端落库的数据库协议表（SQLite artifacts/protocol.db 的 protocol_frame
表；缺库时回退读导出的 artifacts/protocol_table.csv），按接口输出 JSON；
`--serve` 时用标准库 http.server 提供：
  GET /api/protocol/frames   -> 协议表 JSON（前端据此显示 version/type）
  GET /                      -> 一个最小前端页面（fetch 接口并渲染版本列）

接口对 version 展示同时给出原始数值 version 与展示串 version_display，
并保留帧头字节 frame_header——前端据此显示版本，无需自行解包。

用法：
  python3 -I acceptance/frontend_api.py --emit --dir artifacts
  python3 -I acceptance/frontend_api.py --serve 127.0.0.1:18080 --dir artifacts
"""
import argparse
import csv
import json
import os
import sqlite3
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def load_frames_from_db(db_path: str):
    frames = []
    con = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True)
    try:
        cur = con.execute(
            "SELECT record_id, record_name, version, type, frame_byte "
            "FROM protocol_frame ORDER BY record_id")
        for rid, name, ver, typ, frame in cur:
            frames.append({
                "record_id": int(rid),
                "name": name,
                "version": int(ver),
                "type": int(typ),
                "frame_header": f"0x{int(frame):02x}",
                "version_display": f"v{int(ver)}",
            })
    finally:
        con.close()
    return frames


def load_frames_from_csv(csv_path: str):
    frames = []
    with open(csv_path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if row.get("accepted") != "1":
                continue
            frames.append({
                "record_id": int(row["record_id"]),
                "name": row["record_name"],
                "version": int(row["version"]),
                "type": int(row["type"]),
                "frame_header": row["frame_byte_hex"].lower(),
                "version_display": f"v{int(row['version'])}",
            })
    return frames


def load_frames(dir_path: str):
    db_path = os.path.join(dir_path, "protocol.db")
    if os.path.exists(db_path):
        return load_frames_from_db(db_path), "sqlite:protocol.db/protocol_frame"
    return load_frames_from_csv(os.path.join(dir_path, "protocol_table.csv")), \
        "csv:protocol_table.csv"


def api_payload(frames, source):
    return {
        "api": "/api/protocol/frames",
        "codec": "hdr8 explicit shift/mask, wire: version=high nibble, type=low nibble",
        "source": source,
        "count": len(frames),
        "frames": frames,
    }


PAGE = """<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8">
<title>协议帧版本</title>
<style>body{font-family:system-ui,sans-serif;margin:2rem}
table{border-collapse:collapse}td,th{border:1px solid #ccc;padding:.4rem .8rem}
th{background:#f4f4f4}</style></head>
<body><h1>协议帧头（version / type 打包于一个字节）</h1>
<table><thead><tr><th>ID</th><th>记录</th><th>版本(接口字段)</th><th>类型</th><th>帧字节</th></tr></thead>
<tbody id="rows"><tr><td colspan="5">加载中…</td></tr></tbody></table>
<script>
fetch('/api/protocol/frames').then(r=>r.json()).then(d=>{
  document.getElementById('rows').innerHTML = d.frames.map(f=>
    `<tr><td>${f.record_id}</td><td>${f.name}</td>`+
    `<td><b>${f.version_display}</b> (version=${f.version})</td>`+
    `<td>${f.type}</td><td><code>${f.frame_header}</code></td></tr>`).join('');
});
</script></body></html>"""


def make_handler(payload):
    class Handler(BaseHTTPRequestHandler):
        def _send(self, code, ctype, body: bytes):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.path.split("?", 1)[0] == "/api/protocol/frames":
                self._send(200, "application/json; charset=utf-8",
                           json.dumps(payload, ensure_ascii=False,
                                      indent=2).encode())
            elif self.path in ("/", "/index.html"):
                self._send(200, "text/html; charset=utf-8", PAGE.encode())
            else:
                self._send(404, "text/plain; charset=utf-8", b"not found")

        def log_message(self, fmt, *args):
            sys.stderr.write("[frontend-api] " + fmt % args + "\n")

    return Handler


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default="artifacts")
    ap.add_argument("--emit", action="store_true",
                    help="write frontend_api_response.json into --dir and print it")
    ap.add_argument("--serve", default="", metavar="HOST:PORT")
    args = ap.parse_args()

    frames, source = load_frames(args.dir)
    payload = api_payload(frames, source)

    if args.emit or not args.serve:
        out = os.path.join(args.dir, "frontend_api_response.json")
        with open(out, "w", encoding="utf-8") as f:
            json.dump(payload, f, ensure_ascii=False, indent=2)
            f.write("\n")
        print(json.dumps(payload, ensure_ascii=False, indent=2))
        print(f"[frontend_api] wrote {out} ({len(frames)} frames)",
              file=sys.stderr)

    if args.serve:
        host, port_s = args.serve.rsplit(":", 1)
        httpd = ThreadingHTTPServer((host, int(port_s)), make_handler(payload))
        print(f"[frontend_api] listening on http://{host}:{port_s}",
              file=sys.stderr)
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            httpd.server_close()


if __name__ == "__main__":
    main()
