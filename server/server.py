#!/usr/bin/env python3
"""server.py —— alloc0 服务端写路径的最小真实服务。

链路：HTTP 请求 -> alloc_bridge (ctypes) -> build/liballoc0.so (C 核心)
      -> SQLite alloc_records 分配表 -> GET /api/allocations 供前端展示。

仅使用 Python 标准库；多线程 HTTP（ThreadingHTTPServer），C 核心内部
有互斥锁/原子操作，可安全并发调用。

用法：
  python3 server/server.py [--host 127.0.0.1] [--port 8080]
                           [--db server/data/alloc.db]
                           [--lib build/liballoc0.so]
"""
from __future__ import annotations

import argparse
import json
import sys
import threading
import traceback
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse, parse_qs

sys.path.insert(0, str(Path(__file__).resolve().parent))

import alloc_bridge as bridge  # noqa: E402
from db import AllocDB  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
WEB_INDEX = Path(__file__).resolve().parent / "web" / "index.html"
MAX_API_BYTES = 256 * 1024 * 1024  # 接口侧上限；验收档位最大 64MiB


class AllocService:
    """把 C 句柄、SQLite 分配表与 HTTP 语义串起来。"""

    def __init__(self, db_path: str, lib_path: str | None):
        if lib_path:
            import os
            os.environ["ALLOC0_LIB"] = lib_path
        bridge._load()
        self.db = AllocDB(db_path)
        self._handles: dict[int, bridge.AllocHandle] = {}
        self._lock = threading.Lock()

    def alloc(self, n: int, elem: int) -> dict:
        if n < 0 or elem < 0:
            raise ValueError("n/elem 必须非负")
        requested = n * elem
        if requested > MAX_API_BYTES:
            raise ValueError(f"请求 {requested} 字节超过接口上限 {MAX_API_BYTES}")
        h = bridge.allocate(n, elem)
        kind = "zero_guard" if h.is_zero_guard else "block"
        rec = self.db.insert(
            n=h.n, elem=h.elem, requested_bytes=h.bytes,
            result_kind=kind, ptr_hex=f"0x{h.ptr:x}", usable_size=h.usable,
        )
        with self._lock:
            self._handles[rec["id"]] = h
        return rec

    def free(self, rec_id: int) -> dict:
        rec = self.db.get(rec_id)
        if rec is None:
            raise KeyError(f"分配记录 id={rec_id} 不存在")
        with self._lock:
            h = self._handles.pop(rec_id, None)
        if h is not None:
            h.free()
        elif rec["ptr_hex"]:
            # 兜底：同进程内按记录的裸指针释放（C 层会校验块头魔数）。
            bridge.free_pointer(int(rec["ptr_hex"], 16))
        return self.db.mark_freed(rec_id) or rec

    def write(self, rec_id: int, data_hex: str, offset: int = 0) -> dict:
        rec = self.db.get(rec_id)
        if rec is None:
            raise KeyError(f"分配记录 id={rec_id} 不存在")
        data = bytes.fromhex(data_hex or "")
        with self._lock:
            h = self._handles.get(rec_id)
        if h is None:
            raise RuntimeError("句柄已释放或不在本进程句柄表中")
        try:
            written = h.write(data, offset)
        except bridge.ZeroSizeWriteError as exc:
            # 服务端写路径对零块的错误写入：明确失败，且绝不触碰只读页。
            return {"ok": False, "write_failed": True, "error": str(exc),
                    "record_id": rec_id}
        self.db.add_written(rec_id, written)
        return {"ok": True, "record_id": rec_id, "offset": offset,
                "written": written, "readback_hex": h.read(written, offset).hex()}

    def read(self, rec_id: int, length: int, offset: int = 0) -> dict:
        rec = self.db.get(rec_id)
        if rec is None:
            raise KeyError(f"分配记录 id={rec_id} 不存在")
        with self._lock:
            h = self._handles.get(rec_id)
        if h is None:
            raise RuntimeError("句柄已释放或不在本进程句柄表中")
        data = h.read(length, offset)
        return {"ok": True, "record_id": rec_id, "offset": offset,
                "length": len(data), "data_hex": data.hex()}

    def probe_zero(self, n: int | None, elem: int | None, rec_id: int | None) -> dict:
        if rec_id is not None:
            rec = self.db.get(rec_id)
            if rec is None:
                raise KeyError(f"分配记录 id={rec_id} 不存在")
            n, elem = rec["request_n"], rec["request_elem"]
        if n is None:
            n, elem = 0, 16
        return bridge.probe_write_failure(n, elem or 1, write_bytes=1)


def make_handler(service: AllocService):
    class Handler(BaseHTTPRequestHandler):
        server_version = "Alloc0Feedback/1.0"

        def log_message(self, fmt, *args):  # 简洁日志，交给 e2e/verify 收集
            sys.stderr.write("[server] %s - %s\n" % (self.address_string(), fmt % args))

        def _json(self, status: int, payload: dict | list):
            body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _html(self, path: Path):
            try:
                body = path.read_bytes()
            except OSError:
                self._json(404, {"ok": False, "error": "frontend missing"})
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _body_json(self) -> dict:
            length = int(self.headers.get("Content-Length", 0) or 0)
            if length <= 0:
                return {}
            raw = self.rfile.read(length)
            try:
                data = json.loads(raw.decode("utf-8"))
            except json.JSONDecodeError as exc:
                raise ValueError(f"请求体不是合法 JSON: {exc}") from exc
            if not isinstance(data, dict):
                raise ValueError("请求体必须是 JSON 对象")
            return data

        def do_GET(self):
            parsed = urlparse(self.path)
            path = parsed.path
            try:
                if path == "/" or path == "/index.html":
                    self._html(WEB_INDEX)
                elif path == "/api/health":
                    self._json(200, {"ok": True, "service": "alloc0",
                                     "db": service.db.path,
                                     "core": bridge.core_stats()})
                elif path == "/api/stats":
                    self._json(200, {"ok": True, "core": bridge.core_stats(),
                                     "db": service.db.requested_size_summary(),
                                     "kinds": service.db.counts_by_kind()})
                elif path == "/api/allocations":
                    qs = parse_qs(parsed.query)
                    limit = int(qs.get("limit", ["200"])[0])
                    offset = int(qs.get("offset", ["0"])[0])
                    self._json(200, {"ok": True,
                                     "records": service.db.list_records(limit, offset),
                                     "summary": service.db.requested_size_summary()})
                else:
                    self._json(404, {"ok": False, "error": f"未知路径 {path}"})
            except Exception as exc:  # noqa: BLE001
                traceback.print_exc()
                self._json(500, {"ok": False, "error": str(exc)})

        def do_POST(self):
            parsed = urlparse(self.path)
            path = parsed.path
            try:
                body = self._body_json()
                if path == "/api/alloc":
                    if "bytes" in body and body["bytes"] is not None:
                        b = int(body["bytes"])
                        if b < 0:
                            raise ValueError("bytes 不能为负")
                        rec = service.alloc(b, 1)
                    else:
                        n = int(body.get("n", 0))
                        elem = int(body.get("elem", 1))
                        rec = service.alloc(n, elem)
                    self._json(201, {"ok": True, "record": rec})
                elif path == "/api/free":
                    rec = service.free(int(body["id"]))
                    self._json(200, {"ok": True, "record": rec})
                elif path == "/api/write":
                    result = service.write(
                        int(body["id"]), str(body.get("data_hex", "")),
                        int(body.get("offset", 0)))
                    self._json(200 if result.get("ok") else 409, result)
                elif path == "/api/read":
                    result = service.read(
                        int(body["id"]), int(body.get("length", 1)),
                        int(body.get("offset", 0)))
                    self._json(200, result)
                elif path == "/api/probe-zero":
                    result = service.probe_zero(
                        body.get("n"), body.get("elem"),
                        body.get("id"))
                    self._json(200, {"ok": True, "probe": result})
                else:
                    self._json(404, {"ok": False, "error": f"未知路径 {path}"})
            except KeyError as exc:
                self._json(404, {"ok": False, "error": str(exc)})
            except (ValueError, TypeError) as exc:
                self._json(400, {"ok": False, "error": str(exc)})
            except Exception as exc:  # noqa: BLE001
                traceback.print_exc()
                self._json(500, {"ok": False, "error": str(exc)})

    return Handler


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="alloc0 分配记录服务")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--db", default=str(ROOT / "server" / "data" / "alloc.db"))
    ap.add_argument("--lib", default=None, help="liballoc0.so 路径")
    args = ap.parse_args(argv)

    service = AllocService(args.db, args.lib)
    httpd = ThreadingHTTPServer((args.host, args.port), make_handler(service))
    actual_port = httpd.server_address[1]
    print(f"ALLOC0_SERVER_READY http://{args.host}:{actual_port} db={args.db}",
          flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
        service.db.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
