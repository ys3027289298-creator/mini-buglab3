#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
fd_server.py —— 描述符状态服务。

职责：
  * 服务端的文件读写路径全部经过 dupclose 模块的代际描述符表
    （server/libdupclose.so，由 src/dupclose.c 编译，ctypes 调用）；
  * 每次打开写一行 fd_descriptor（描述符表），每次关闭尝试写 fd_close_log，
    包括被代际拦下的重复关闭（result=rejected, errno=EBADF）——关闭记录落数据库；
  * 提供 JSON 接口给前端：/api/state、/api/open、/api/close、/api/read、
    /api/write、/api/demo/aba、/api/records、/api/close_log；
  * 同时托管 server/web 下的静态前端，按接口显示每个文件的打开状态。

只用 Python 标准库（http.server / sqlite3 / ctypes），无需 pip 安装。
C 表本身是单线程语义，本服务用一把全局锁把“C 表操作 + SQLite 写入”串行化。
"""

from __future__ import annotations

import argparse
import base64
import ctypes
import json
import os
import sqlite3
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse, parse_qs

HERE = Path(__file__).resolve().parent
WEB_DIR = HERE / "web"
DEFAULT_LIB = HERE / "libdupclose.so"
DEFAULT_DB = HERE / "data" / "fd_descriptors.db"

O_RDONLY = os.O_RDONLY
O_RDWR = os.O_RDWR
O_CREAT = os.O_CREAT
O_CLOEXEC = getattr(os, "O_CLOEXEC", 0)
EBADF = 9

# ---------------------------------------------------------------- 原生表绑定

class FdTable:
    def __init__(self, lib_path: Path, cap: int):
        if not lib_path.exists():
            raise SystemExit(
                f"找不到原生库 {lib_path}，请先运行 server/build_native.sh")
        self.lib = ctypes.CDLL(str(lib_path), use_errno=True)
        L = self.lib
        L.fdt_create.restype = ctypes.c_void_p
        L.fdt_create.argtypes = [ctypes.c_uint]
        L.fdt_destroy.argtypes = [ctypes.c_void_p]
        L.fdt_open.restype = ctypes.c_uint64
        L.fdt_open.argtypes = [ctypes.c_void_p, ctypes.c_char_p,
                               ctypes.c_int, ctypes.c_uint, ctypes.c_char_p]
        L.fdt_adopt.restype = ctypes.c_uint64
        L.fdt_adopt.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_char_p]
        L.fdt_close.restype = ctypes.c_int
        L.fdt_close.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
        L.fdt_read.restype = ctypes.c_long
        L.fdt_read.argtypes = [ctypes.c_void_p, ctypes.c_uint64,
                               ctypes.c_void_p, ctypes.c_size_t]
        L.fdt_write.restype = ctypes.c_long
        L.fdt_write.argtypes = [ctypes.c_void_p, ctypes.c_uint64,
                                ctypes.c_void_p, ctypes.c_size_t]
        L.fdt_pread.restype = ctypes.c_long
        L.fdt_pread.argtypes = [ctypes.c_void_p, ctypes.c_uint64,
                                ctypes.c_void_p, ctypes.c_size_t, ctypes.c_longlong]
        L.fdt_pwrite.restype = ctypes.c_long
        L.fdt_pwrite.argtypes = [ctypes.c_void_p, ctypes.c_uint64,
                                 ctypes.c_void_p, ctypes.c_size_t, ctypes.c_longlong]
        L.fdt_live.restype = ctypes.c_uint
        L.fdt_live.argtypes = [ctypes.c_void_p]
        L.fdt_capacity.restype = ctypes.c_uint
        L.fdt_capacity.argtypes = [ctypes.c_void_p]
        L.fdt_opens.restype = ctypes.c_ulong
        L.fdt_opens.argtypes = [ctypes.c_void_p]
        L.fdt_closes.restype = ctypes.c_ulong
        L.fdt_closes.argtypes = [ctypes.c_void_p]
        L.fdt_slot_index.restype = ctypes.c_uint
        L.fdt_slot_index.argtypes = [ctypes.c_uint64]
        L.fdt_generation.restype = ctypes.c_uint
        L.fdt_generation.argtypes = [ctypes.c_uint64]

        self.t = L.fdt_create(ctypes.c_uint(cap))
        if not self.t:
            raise SystemExit(f"fdt_create({cap}) 失败: {ctypes.get_errno()}")
        self.cap = cap
        self.lock = threading.RLock()

    def _errno(self) -> int:
        return ctypes.get_errno()

    def open(self, path: str, owner: str | None, create: bool = True) -> int:
        flags = O_RDWR | O_CLOEXEC
        if create:
            flags |= O_CREAT
        handle = self.lib.fdt_open(
            self.t, os.fsencode(path), ctypes.c_int(flags),
            ctypes.c_uint(0o644), os.fsencode(owner) if owner else None)
        if handle == 0:
            raise FdError(self._errno(), f"fdt_open 失败: {os.strerror(self._errno())}")
        return int(handle)

    def close(self, handle: int) -> tuple[int, int]:
        rc = self.lib.fdt_close(self.t, ctypes.c_uint64(handle))
        return rc, self._errno()

    def read(self, handle: int, n: int, offset: int | None = None) -> bytes:
        buf = ctypes.create_string_buffer(n)
        if offset is None:
            got = self.lib.fdt_read(self.t, ctypes.c_uint64(handle), buf, n)
        else:
            got = self.lib.fdt_pread(self.t, ctypes.c_uint64(handle), buf, n,
                                     ctypes.c_longlong(offset))
        if got < 0:
            raise FdError(self._errno(), f"读失败: {os.strerror(self._errno())}")
        return buf.raw[:got]

    def write(self, handle: int, data: bytes, offset: int | None = None) -> int:
        total = 0
        if offset is not None:
            got = self.lib.fdt_pwrite(
                self.t, ctypes.c_uint64(handle), data, len(data),
                ctypes.c_longlong(offset))
            if got < 0:
                raise FdError(self._errno(), f"写失败: {os.strerror(self._errno())}")
            return int(got)
        # 顺序写：常规文件一次通常写完，循环兜底短写。
        while total < len(data):
            chunk = data[total:]
            got = self.lib.fdt_write(self.t, ctypes.c_uint64(handle),
                                     chunk, len(chunk))
            if got < 0:
                raise FdError(self._errno(), f"写失败: {os.strerror(self._errno())}")
            if got == 0:
                break
            total += int(got)
        return total

    def stats(self) -> dict:
        return {
            "capacity": int(self.lib.fdt_capacity(self.t)),
            "live": int(self.lib.fdt_live(self.t)),
            "opens": int(self.lib.fdt_opens(self.t)),
            "closes": int(self.lib.fdt_closes(self.t)),
        }

    def slot_gen(self, handle: int) -> tuple[int, int]:
        return (int(self.lib.fdt_slot_index(ctypes.c_uint64(handle))),
                int(self.lib.fdt_generation(ctypes.c_uint64(handle))))

    def destroy(self) -> None:
        if self.t:
            self.lib.fdt_destroy(self.t)
            self.t = None


class FdError(Exception):
    def __init__(self, errno: int, message: str):
        super().__init__(message)
        self.errno = errno


# ---------------------------------------------------------------- SQLite 表

SCHEMA = """
CREATE TABLE IF NOT EXISTS fd_descriptor (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    handle      INTEGER NOT NULL,          -- 打包句柄 (gen<<32)|slot
    slot        INTEGER NOT NULL,
    generation  INTEGER NOT NULL,
    path        TEXT NOT NULL,
    owner       TEXT,
    status      TEXT NOT NULL DEFAULT 'open',   -- open | closed
    opened_at   REAL NOT NULL,
    closed_at   REAL,
    close_rc    INTEGER,
    close_errno INTEGER
);
CREATE INDEX IF NOT EXISTS idx_fd_desc_status ON fd_descriptor(status);
CREATE INDEX IF NOT EXISTS idx_fd_desc_handle ON fd_descriptor(handle);

CREATE TABLE IF NOT EXISTS fd_close_log (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    ts         REAL NOT NULL,
    handle     INTEGER NOT NULL,
    slot       INTEGER,
    generation INTEGER,
    accepted   INTEGER NOT NULL,           -- 1=第一次有效关闭 0=被拒（重复/非法）
    rc         INTEGER NOT NULL,
    errno      INTEGER,
    detail     TEXT
);
"""


class Store:
    def __init__(self, db_path: Path):
        db_path.parent.mkdir(parents=True, exist_ok=True)
        self.db_path = db_path
        self.conn = sqlite3.connect(str(db_path), check_same_thread=False)
        self.conn.row_factory = sqlite3.Row
        self.conn.executescript(SCHEMA)
        self.conn.commit()
        self.lock = threading.RLock()

    def insert_open(self, handle: int, slot: int, gen: int, path: str,
                    owner: str | None) -> int:
        with self.lock:
            cur = self.conn.execute(
                "INSERT INTO fd_descriptor(handle,slot,generation,path,owner,"
                "status,opened_at) VALUES(?,?,?,?,?,'open',?)",
                (handle, slot, gen, path, owner, time.time()))
            self.conn.commit()
            return int(cur.lastrowid)

    def mark_closed(self, handle: int, rc: int, err: int) -> None:
        with self.lock:
            self.conn.execute(
                "UPDATE fd_descriptor SET status='closed', closed_at=?, "
                "close_rc=?, close_errno=? WHERE id=("
                "SELECT id FROM fd_descriptor WHERE handle=? AND status='open' "
                "ORDER BY id DESC LIMIT 1)",
                (time.time(), rc, err, handle))
            self.conn.commit()

    def insert_close_log(self, handle: int, accepted: bool, rc: int,
                         err: int | None, detail: str) -> None:
        slot, gen = FdService.peek_slot_gen(handle)
        with self.lock:
            self.conn.execute(
                "INSERT INTO fd_close_log(ts,handle,slot,generation,accepted,"
                "rc,errno,detail) VALUES(?,?,?,?,?,?,?,?)",
                (time.time(), handle, slot, gen, 1 if accepted else 0,
                 rc, err, detail))
            self.conn.commit()

    def open_rows(self) -> list[dict]:
        with self.lock:
            rows = self.conn.execute(
                "SELECT * FROM fd_descriptor WHERE status='open' "
                "ORDER BY id DESC").fetchall()
        return [dict(r) for r in rows]

    def records(self, limit: int = 100) -> list[dict]:
        with self.lock:
            rows = self.conn.execute(
                "SELECT * FROM fd_descriptor ORDER BY id DESC LIMIT ?",
                (limit,)).fetchall()
        return [dict(r) for r in rows]

    def close_log(self, limit: int = 100) -> list[dict]:
        with self.lock:
            rows = self.conn.execute(
                "SELECT * FROM fd_close_log ORDER BY id DESC LIMIT ?",
                (limit,)).fetchall()
        return [dict(r) for r in rows]

    def close(self) -> None:
        with self.lock:
            self.conn.close()


# ---------------------------------------------------------------- 业务服务

class FdService:
    _table: FdTable | None = None

    @staticmethod
    def peek_slot_gen(handle: int) -> tuple[int | None, int | None]:
        # 仅用于日志展示：不做校验，解码失败返回 None。
        try:
            return (int(handle) & 0xFFFFFFFF, int(handle) >> 32)
        except Exception:
            return None, None

    def __init__(self, table: FdTable, store: Store):
        self.table = table
        self.store = store
        self.lock = table.lock  # 与 C 表调用共用一把锁

    def open_file(self, path: str, owner: str | None) -> dict:
        with self.lock:
            handle = self.table.open(path, owner)
            slot, gen = self.table.slot_gen(handle)
            row_id = self.store.insert_open(handle, slot, gen, path, owner)
            return {"ok": True, "id": row_id, "handle": handle,
                    "handle_hex": f"0x{handle:016x}", "slot": slot,
                    "generation": gen, "path": path, "owner": owner,
                    "status": "open"}

    def close_handle(self, handle: int) -> dict:
        with self.lock:
            rc, err = self.table.close(handle)
            if rc == 0:
                self.store.mark_closed(handle, 0, 0)
                self.store.insert_close_log(handle, True, 0, 0, "first valid close")
                return {"ok": True, "handle": handle, "status": "closed"}
            detail = f"close rejected: {os.strerror(err)}"
            self.store.insert_close_log(handle, False, rc, err, detail)
            return {"ok": False, "handle": handle, "error": os.strerror(err),
                    "errno": err, "rejected": True}

    def read_handle(self, handle: int, n: int, offset: int | None) -> dict:
        with self.lock:
            data = self.table.read(handle, max(1, min(n, 1 << 20)), offset)
        return {"ok": True, "handle": handle, "bytes": len(data),
                "text": data.decode("utf-8", errors="replace"),
                "data_b64": base64.b64encode(data).decode("ascii")}

    def write_handle(self, handle: int, text: str | None,
                     data_b64: str | None, offset: int | None) -> dict:
        if data_b64 is not None:
            data = base64.b64decode(data_b64)
        else:
            data = (text or "").encode("utf-8")
        with self.lock:
            written = self.table.write(handle, data, offset)
        return {"ok": True, "handle": handle, "written": written}

    def state(self) -> dict:
        with self.lock:
            stats = self.table.stats()
        stats["open_files"] = self.store.open_rows()
        stats["rejected_closes"] = sum(
            1 for r in self.store.close_log(100000) if not r["accepted"])
        return stats

    def demo_aba(self, demo_dir: str) -> dict:
        """在服务内跑一遍题目事故序列，并把每一步落库，返回完整证据。"""
        os.makedirs(demo_dir, exist_ok=True)
        path_a = os.path.join(demo_dir, "A.dat")
        path_b = os.path.join(demo_dir, "B.dat")
        content_a = "A-file-content-0123456789\n"
        content_b = "B-file-content-ABCDEFGHIJ\n"
        marker = "MARKER-WROTE-B "
        with open(path_a, "w", encoding="utf-8") as f:
            f.write(content_a)
        with open(path_b, "w", encoding="utf-8") as f:
            f.write(content_b)

        steps: list[dict] = []

        def step(name: str, ok: bool, extra: dict | None = None):
            rec = {"step": name, "ok": bool(ok)}
            if extra:
                # 接口返回体里也带 ok 字段，合并时以本步骤判定为准，避免关键字冲突。
                rec.update({k: v for k, v in extra.items() if k != "ok"})
            steps.append(rec)

        a = self.open_file(path_a, "demo-A")
        hA = a["handle"]
        step("open A", True, {"handle": hA, "slot": a["slot"],
                              "generation": a["generation"]})

        c1 = self.close_handle(hA)
        step("first close A", c1["ok"], c1)

        b = self.open_file(path_b, "demo-B")
        hB = b["handle"]
        reuse = b["slot"] == a["slot"] and b["generation"] == a["generation"] + 1
        step("open B between closes (slot reuse + gen advance)", b["ok"] and reuse,
             {"handle": hB, "slot": b["slot"], "generation": b["generation"],
              "same_slot": b["slot"] == a["slot"],
              "gen_advanced": b["generation"] == a["generation"] + 1})

        c2 = self.close_handle(hA)  # 多余的第二次关闭
        step("second close of stale A handle must fail EBADF",
             (not c2["ok"]) and c2.get("errno") == EBADF, c2)

        w = self.write_handle(hB, marker, None, 0)
        step("write marker through B", w["written"] == len(marker.encode()), w)

        r = self.read_handle(hB, 64, 0)
        step("read back through B equals marker", r["text"].startswith(marker),
             {"text": r["text"][:len(marker)]})

        with open(path_a, "r", encoding="utf-8") as f:
            disk_a = f.read()
        with open(path_b, "r", encoding="utf-8") as f:
            disk_b = f.read()
        a_intact = disk_a == content_a
        b_marker = disk_b.startswith(marker) and disk_b[len(marker):] == content_b[len(marker):]
        step("disk A untouched", a_intact)
        step("marker landed in B and B tail intact", b_marker)

        cb = self.close_handle(hB)
        step("close B once", cb["ok"], cb)
        cb2 = self.close_handle(hB)
        step("close B again must fail",
             (not cb2["ok"]) and cb2.get("errno") == EBADF, cb2)

        integrity = all(s["ok"] for s in steps)
        return {"ok": integrity, "integrity_ok": integrity,
                "steps": steps, "dir": demo_dir}


# ---------------------------------------------------------------- HTTP 层

class Handler(BaseHTTPRequestHandler):
    service: FdService | None = None  # 由 main 注入

    server_version = "FdStatus/1.0"

    def log_message(self, fmt, *args):
        sys.stderr.write(f"[fd_server] {self.address_string()} {fmt % args}\n")

    def _json(self, obj: dict, status: int = 200):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _body(self) -> dict:
        length = int(self.headers.get("Content-Length", 0) or 0)
        if length <= 0:
            return {}
        raw = self.rfile.read(length)
        try:
            obj = json.loads(raw.decode("utf-8"))
            return obj if isinstance(obj, dict) else {}
        except json.JSONDecodeError:
            return {}

    def _serve_static(self, rel: str, ctype: str):
        path = (WEB_DIR / rel).resolve()
        if not str(path).startswith(str(WEB_DIR.resolve())) or not path.is_file():
            self.send_error(404, "not found")
            return
        data = path.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        parsed = urlparse(self.path)
        path = parsed.path
        qs = parse_qs(parsed.query)
        svc = self.service
        try:
            if path == "/" or path == "/index.html":
                self._serve_static("index.html", "text/html; charset=utf-8")
            elif path == "/app.js":
                self._serve_static("app.js", "application/javascript; charset=utf-8")
            elif path == "/styles.css":
                self._serve_static("styles.css", "text/css; charset=utf-8")
            elif path == "/api/state":
                self._json(svc.state())
            elif path == "/api/records":
                limit = int(qs.get("limit", ["100"])[0])
                self._json({"records": svc.store.records(limit)})
            elif path == "/api/close_log":
                limit = int(qs.get("limit", ["100"])[0])
                self._json({"close_log": svc.store.close_log(limit)})
            elif path == "/api/health":
                self._json({"ok": True})
            else:
                self.send_error(404, "unknown path")
        except FdError as e:
            self._json({"ok": False, "error": str(e), "errno": e.errno},
                       409 if e.errno == EBADF else 400)
        except Exception as e:  # noqa: BLE001
            self._json({"ok": False, "error": f"{type(e).__name__}: {e}"}, 500)

    def do_POST(self):
        path = urlparse(self.path).path
        body = self._body()
        svc = self.service
        try:
            if path == "/api/open":
                p = str(body.get("path") or "").strip()
                if not p:
                    self._json({"ok": False, "error": "path required"}, 400)
                    return
                self._json(svc.open_file(p, body.get("owner")))
            elif path == "/api/close":
                handle = int(body.get("handle"))
                res = svc.close_handle(handle)
                self._json(res, 200 if res.get("ok") else 409)
            elif path == "/api/read":
                handle = int(body.get("handle"))
                n = int(body.get("n", 256))
                offset = body.get("offset")
                self._json(svc.read_handle(handle, n,
                                           int(offset) if offset is not None else None))
            elif path == "/api/write":
                handle = int(body.get("handle"))
                offset = body.get("offset")
                self._json(svc.write_handle(
                    handle, body.get("text"), body.get("data_b64"),
                    int(offset) if offset is not None else None))
            elif path == "/api/demo/aba":
                demo_dir = str(body.get("dir") or
                               os.path.join("/tmp", "dupclose_server_demo"))
                self._json(svc.demo_aba(demo_dir))
            else:
                self.send_error(404, "unknown path")
        except FdError as e:
            self._json({"ok": False, "error": str(e), "errno": e.errno},
                       409 if e.errno == EBADF else 400)
        except (ValueError, TypeError) as e:
            self._json({"ok": False, "error": f"bad request: {e}"}, 400)
        except Exception as e:  # noqa: BLE001
            self._json({"ok": False, "error": f"{type(e).__name__}: {e}"}, 500)


def main() -> int:
    ap = argparse.ArgumentParser(description="代际描述符表状态服务")
    ap.add_argument("--host", default=os.environ.get("FDT_HOST", "127.0.0.1"))
    ap.add_argument("--port", type=int, default=int(os.environ.get("FDT_PORT", "18080")))
    ap.add_argument("--db", default=os.environ.get("FDT_DB", str(DEFAULT_DB)))
    ap.add_argument("--lib", default=os.environ.get("FDT_LIB", str(DEFAULT_LIB)))
    ap.add_argument("--cap", type=int, default=int(os.environ.get("FDT_CAP", "6536")))
    args = ap.parse_args()

    table = FdTable(Path(args.lib), args.cap)
    store = Store(Path(args.db))
    Handler.service = FdService(table, store)

    httpd = ThreadingHTTPServer((args.host, args.port), Handler)
    actual_port = httpd.server_address[1]
    sys.stderr.write(
        f"[fd_server] listening on http://{args.host}:{actual_port} "
        f"cap={args.cap} db={args.db} lib={args.lib}\n")
    sys.stderr.flush()
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
        store.close()
        table.destroy()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
