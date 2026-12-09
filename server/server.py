#!/usr/bin/env python3
"""ptrmove 偏移读路径服务。

把 C 核心（build/libptrmove.so）用在服务端读路径上：
  * POST /api/datasets        创建确定性元素数据集（宽度 1..32）；
  * POST /api/reads           按 {dataset, start_pos, steps} 读一个元素，
                              偏移位置由 C pm_position 计算、读取由 C
                              pm_read_elem 完成，每次读取落 SQLite 偏移表
                              offset_records（视图 offset_table）；
  * GET  /api/offset-records 偏移表记录（前端按接口显示每次读的位置）；
  * GET  /api/datasets        数据集列表；
  * GET  /api/health          健康检查与 C 库信息；
  * GET  /                   前端页面 server/web/index.html。

只用 Python 标准库（http.server + sqlite3 + ctypes）。
"""

from __future__ import annotations

import argparse
import json
import os
import sqlite3
import sys
import threading
import traceback
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from dataset import MAX_WIDTH, MAX_ELEMS, Dataset, decode_value, make_dataset  # noqa: E402
from ptrmove_bridge import PtrMoveError, PtrMoveLib  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_DB = os.path.join(ROOT, "server", "data", "ptrmove.db")
DEFAULT_LIB = os.path.join(ROOT, "build", "libptrmove.so")
DEFAULT_WEB = os.path.join(ROOT, "server", "web")

_NAME_CHARS = frozenset(
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")

DB_SCHEMA = """
CREATE TABLE IF NOT EXISTS datasets (
    name        TEXT PRIMARY KEY,
    elem_width  INTEGER NOT NULL,
    n_elems     INTEGER NOT NULL,
    created_at  TEXT NOT NULL
);
-- 偏移表：每一次按偏移读取都落一行，position 是 C 核心算出的字节位置。
CREATE TABLE IF NOT EXISTS offset_records (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    ts           TEXT NOT NULL,
    dataset      TEXT NOT NULL,
    start_pos    INTEGER NOT NULL,
    elem_width   INTEGER NOT NULL,
    steps        INTEGER NOT NULL,
    position     INTEGER,
    elem_index   INTEGER NOT NULL,
    value_hex    TEXT NOT NULL DEFAULT '',
    value_int    TEXT,
    status       TEXT NOT NULL DEFAULT 'ok',
    detail       TEXT NOT NULL DEFAULT ''
);
CREATE INDEX IF NOT EXISTS idx_offset_records_id ON offset_records(id);
-- 便于按“偏移表”名字直接查询的只读视图。
CREATE VIEW IF NOT EXISTS offset_table AS
    SELECT id, ts, dataset, start_pos AS start_pos, elem_width AS width,
           steps, position, elem_index, value_hex, value_int, status
    FROM offset_records;
"""


def now_ts() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


class OffsetService:
    def __init__(self, db_path: str, lib_path: str):
        self.db_path = db_path
        os.makedirs(os.path.dirname(os.path.abspath(db_path)), exist_ok=True)
        self.lib = PtrMoveLib(lib_path)
        self._datasets: dict[str, Dataset] = {}
        self._lock = threading.Lock()
        self._init_db()

    def _db(self) -> sqlite3.Connection:
        conn = sqlite3.connect(self.db_path, timeout=10)
        conn.row_factory = sqlite3.Row
        return conn

    def _init_db(self) -> None:
        with self._db() as conn:
            conn.executescript(DB_SCHEMA)

    # ---------- datasets ----------
    def create_dataset(self, name: str, width: int, n_elems: int) -> Dataset:
        # 名字只允许 ASCII 字母、数字和 _ - .，且 1..64 字符。
        if not isinstance(name, str) or not name \
                or len(name) > 64 or any(
                    c not in _NAME_CHARS for c in name):
            raise ValueError("dataset name must be 1..64 chars of [A-Za-z0-9_.-]")
        if not (isinstance(width, int) and 1 <= width <= MAX_WIDTH):
            raise ValueError(f"elem_width must be 1..{MAX_WIDTH}")
        if not (isinstance(n_elems, int) and 1 <= n_elems <= MAX_ELEMS):
            raise ValueError(f"n_elems must be 1..{MAX_ELEMS}")
        with self._lock:
            existing = self._datasets.get(name)
            if existing is not None:
                if existing.elem_width == width and existing.n_elems == n_elems:
                    return existing
                raise ValueError(f"dataset {name!r} already exists with different spec")
        ds = make_dataset(name, width, n_elems)  # 耗时填充在锁外
        with self._lock:
            self._datasets[name] = ds
        with self._db() as conn:
            conn.execute(
                "INSERT OR REPLACE INTO datasets(name, elem_width, n_elems, created_at)"
                " VALUES(?,?,?,?)",
                (name, width, n_elems, now_ts()),
            )
        return ds

    def get_dataset(self, name: str) -> Dataset:
        with self._lock:
            ds = self._datasets.get(name)
        if ds is None:
            # 服务重启后内存为空：从数据库元数据无法重建内容，明确报错。
            raise KeyError(f"dataset {name!r} not loaded; create it via POST /api/datasets")
        return ds

    def list_datasets(self) -> list[dict]:
        with self._lock:
            return [
                {"name": d.name, "elem_width": d.elem_width, "n_elems": d.n_elems,
                 "byte_len": d.byte_len}
                for d in self._datasets.values()
            ]

    # ---------- read path ----------
    def read(self, dataset_name: str, start: int, steps: int) -> dict:
        ds = self.get_dataset(dataset_name)
        w = ds.elem_width
        if not isinstance(start, int) or start < 0:
            raise ValueError("start_pos must be a non-negative integer")
        if not isinstance(steps, int) or steps < 0:
            raise ValueError("steps must be a non-negative integer")

        # 偏移位置一律由 C 核心计算（与验收/基准同一份实现）。
        try:
            position = self.lib.position(start, w, steps)
        except PtrMoveError as exc:
            self._record(dataset_name, start, w, steps, None, steps,
                        "", None, "error", str(exc))
            raise

        try:
            value = self.lib.read_elem(ds.buf, start, w, steps)
        except IndexError as exc:
            self._record(dataset_name, start, w, steps, position, steps,
                        "", None, "out_of_range", str(exc))
            raise

        value_hex = value.hex()
        value_int = decode_value(value_hex, w)
        self._record(dataset_name, start, w, steps, position, steps,
                     value_hex,
                     None if value_int is None else str(value_int),
                     "ok", "")
        return {
            "ok": True,
            "dataset": dataset_name,
            "start_pos": start,
            "elem_width": w,
            "steps": steps,
            "position": position,
            "formula": f"{start} + {steps} × {w} = {position}",
            "elem_index": steps,
            "value_hex": value_hex,
            "value_int": value_int,
            "value_bytes": list(value),
            "core": "libptrmove.so:pm_position+pm_read_elem",
        }

    def _record(self, dataset, start, width, steps, position, elem_index,
                value_hex, value_int, status, detail) -> int:
        with self._db() as conn:
            cur = conn.execute(
                "INSERT INTO offset_records(ts,dataset,start_pos,elem_width,"
                "steps,position,elem_index,value_hex,value_int,status,detail)"
                " VALUES(?,?,?,?,?,?,?,?,?,?,?)",
                (now_ts(), dataset, start, width, steps, position, elem_index,
                 value_hex, value_int, status, detail),
            )
            return int(cur.lastrowid)

    def records(self, limit: int, dataset: str | None,
                ascending: bool) -> list[dict]:
        limit = max(1, min(int(limit), 1000))
        sql = ("SELECT id,ts,dataset,start_pos,elem_width,steps,position,"
               "elem_index,value_hex,value_int,status,detail FROM offset_records")
        args: list = []
        if dataset:
            sql += " WHERE dataset=?"
            args.append(dataset)
        sql += " ORDER BY id " + ("ASC" if ascending else "DESC") + " LIMIT ?"
        args.append(limit)
        with self._db() as conn:
            rows = conn.execute(sql, args).fetchall()
        return [dict(r) for r in rows]

    def counts(self) -> dict:
        with self._db() as conn:
            total = conn.execute("SELECT COUNT(*) c FROM offset_records").fetchone()["c"]
            ok = conn.execute(
                "SELECT COUNT(*) c FROM offset_records WHERE status='ok'").fetchone()["c"]
        return {"total": total, "ok": ok}


def make_handler(service: OffsetService, web_dir: str):
    class Handler(BaseHTTPRequestHandler):
        server_version = "PtrMoveFeedback/1.0"

        def log_message(self, fmt, *args):  # 紧凑日志到 stderr
            sys.stderr.write("[ptrmove] %s - %s\n" % (self.address_string(), fmt % args))

        # ---------- helpers ----------
        def _send_json(self, code: int, obj: dict, extra_headers=None):
            body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            for k, v in (extra_headers or {}).items():
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(body)

        def _read_json(self) -> dict:
            length = int(self.headers.get("Content-Length", 0) or 0)
            if length <= 0:
                return {}
            raw = self.rfile.read(length)
            try:
                data = json.loads(raw.decode("utf-8"))
            except (json.JSONDecodeError, UnicodeDecodeError) as exc:
                raise ValueError(f"invalid JSON body: {exc}")
            if not isinstance(data, dict):
                raise ValueError("JSON body must be an object")
            return data

        def _serve_file(self, rel: str, ctype: str):
            path = os.path.normpath(os.path.join(web_dir, rel))
            if not path.startswith(os.path.normpath(web_dir) + os.sep) or \
                    not os.path.isfile(path):
                self._send_json(404, {"ok": False, "error": "not_found"})
                return
            with open(path, "rb") as fh:
                body = fh.read()
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        # ---------- GET ----------
        def do_GET(self):
            parsed = urlparse(self.path)
            path = parsed.path
            qs = parse_qs(parsed.query)
            try:
                if path in ("/", "/index.html"):
                    self._serve_file("index.html", "text/html; charset=utf-8")
                elif path == "/api/health":
                    self._send_json(200, {
                        "ok": True, "service": "ptrmove-offset-read",
                        "core_lib": service.lib.path,
                        "gate_ns_per_move": 5.0,
                        "counts": service.counts(),
                    })
                elif path == "/api/datasets":
                    self._send_json(200, {"ok": True, "datasets": service.list_datasets()})
                elif path in ("/api/offset-records", "/api/offset_table",
                              "/api/offset-table"):
                    limit = qs.get("limit", ["100"])[0]
                    dataset = qs.get("dataset", [None])[0]
                    ascending = qs.get("order", ["desc"])[0].lower() == "asc"
                    rows = service.records(limit, dataset, ascending)
                    self._send_json(200, {"ok": True, "records": rows,
                                         "count": len(rows)})
                elif path == "/api/counts":
                    self._send_json(200, {"ok": True, **service.counts()})
                elif path == "/favicon.ico":
                    self.send_response(204)
                    self.end_headers()
                else:
                    self._send_json(404, {"ok": False, "error": "not_found",
                                          "path": path})
            except Exception as exc:  # noqa: BLE001
                traceback.print_exc()
                self._send_json(500, {"ok": False, "error": "internal",
                                      "detail": str(exc)})

        # ---------- POST ----------
        def do_POST(self):
            path = urlparse(self.path).path
            try:
                data = self._read_json()
                if path == "/api/datasets":
                    ds = service.create_dataset(
                        data.get("name", ""),
                        int(data.get("elem_width", 4)),
                        int(data.get("n_elems", 100001)),
                    )
                    self._send_json(201, {"ok": True, "dataset": {
                        "name": ds.name, "elem_width": ds.elem_width,
                        "n_elems": ds.n_elems, "byte_len": ds.byte_len}})
                elif path == "/api/reads":
                    try:
                        result = service.read(
                            str(data.get("dataset", "")),
                            int(data.get("start_pos", 0)),
                            int(data.get("steps", 0)),
                        )
                    except KeyError as exc:
                        self._send_json(404, {"ok": False, "error": "dataset_not_found",
                                              "detail": str(exc)})
                    except (ValueError, IndexError, PtrMoveError) as exc:
                        self._send_json(400, {"ok": False,
                                              "error": "read_rejected",
                                              "detail": str(exc)})
                    else:
                        self._send_json(200, result, extra_headers={
                            "X-Offset-Core": "libptrmove.so:pm_position+pm_read_elem"})
                else:
                    self._send_json(404, {"ok": False, "error": "not_found",
                                          "path": path})
            except (ValueError, TypeError) as exc:
                self._send_json(400, {"ok": False, "error": "bad_request",
                                      "detail": str(exc)})
            except Exception as exc:  # noqa: BLE001
                traceback.print_exc()
                self._send_json(500, {"ok": False, "error": "internal",
                                      "detail": str(exc)})

    return Handler


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="ptrmove offset read-path server")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=18091)
    ap.add_argument("--db", default=DEFAULT_DB)
    ap.add_argument("--lib", default=DEFAULT_LIB)
    ap.add_argument("--web", default=DEFAULT_WEB)
    args = ap.parse_args(argv)

    service = OffsetService(args.db, args.lib)
    handler = make_handler(service, args.web)
    httpd = ThreadingHTTPServer((args.host, args.port), handler)
    actual_port = httpd.server_address[1]
    sys.stderr.write(
        f"[ptrmove] serving on http://{args.host}:{actual_port} "
        f"db={args.db} lib={service.lib.path} web={args.web}\n"
    )
    sys.stderr.flush()
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
