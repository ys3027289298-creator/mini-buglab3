"""db.py —— 分配记录落 SQLite“分配表”。

表 alloc_records 每一次 alloc_n/alloc_bytes 对应一行，前端通过
GET /api/allocations 读取并按接口显示每次申请了多少字节。
"""
from __future__ import annotations

import sqlite3
import threading
from pathlib import Path
from typing import Any

SCHEMA = """
CREATE TABLE IF NOT EXISTS alloc_records (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    created_at       TEXT    NOT NULL DEFAULT (datetime('now','localtime')),
    request_n        INTEGER NOT NULL,
    request_elem     INTEGER NOT NULL,
    requested_bytes  INTEGER NOT NULL,
    result_kind      TEXT    NOT NULL
                     CHECK (result_kind IN ('zero_guard','block','null')),
    ptr_hex          TEXT,
    usable_size      INTEGER NOT NULL DEFAULT 0,
    status           TEXT    NOT NULL DEFAULT 'allocated'
                     CHECK (status IN ('allocated','freed')),
    write_bytes      INTEGER NOT NULL DEFAULT 0,
    note             TEXT
);
CREATE INDEX IF NOT EXISTS idx_alloc_records_created
    ON alloc_records(created_at, id);
"""

COLUMNS = (
    "id", "created_at", "request_n", "request_elem", "requested_bytes",
    "result_kind", "ptr_hex", "usable_size", "status", "write_bytes", "note",
)


class AllocDB:
    """线程安全的 SQLite 分配表封装（ThreadingHTTPServer 多线程共用）。"""

    def __init__(self, path: str | Path):
        self.path = str(path)
        if self.path != ":memory:":
            Path(self.path).parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.RLock()
        self._conn = sqlite3.connect(self.path, check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        self._conn.execute("PRAGMA journal_mode=WAL;")
        self._conn.executescript(SCHEMA)
        self._conn.commit()

    def insert(self, *, n: int, elem: int, requested_bytes: int,
               result_kind: str, ptr_hex: str | None, usable_size: int,
               note: str | None = None) -> dict[str, Any]:
        with self._lock:
            cur = self._conn.execute(
                """INSERT INTO alloc_records
                   (request_n, request_elem, requested_bytes, result_kind,
                    ptr_hex, usable_size, note)
                   VALUES (?,?,?,?,?,?,?)""",
                (n, elem, requested_bytes, result_kind, ptr_hex, usable_size, note),
            )
            self._conn.commit()
            return self.get(cur.lastrowid)  # type: ignore[return-value]

    def get(self, rec_id: int) -> dict[str, Any] | None:
        with self._lock:
            row = self._conn.execute(
                f"SELECT {', '.join(COLUMNS)} FROM alloc_records WHERE id=?",
                (rec_id,),
            ).fetchone()
            return dict(row) if row else None

    def mark_freed(self, rec_id: int) -> dict[str, Any] | None:
        with self._lock:
            self._conn.execute(
                "UPDATE alloc_records SET status='freed' WHERE id=? AND status='allocated'",
                (rec_id,),
            )
            self._conn.commit()
            return self.get(rec_id)

    def add_written(self, rec_id: int, nbytes: int) -> None:
        with self._lock:
            self._conn.execute(
                "UPDATE alloc_records SET write_bytes = write_bytes + ? WHERE id=?",
                (nbytes, rec_id),
            )
            self._conn.commit()

    def list_records(self, limit: int = 200, offset: int = 0) -> list[dict[str, Any]]:
        limit = max(1, min(int(limit), 2000))
        with self._lock:
            rows = self._conn.execute(
                f"SELECT {', '.join(COLUMNS)} FROM alloc_records "
                "ORDER BY id DESC LIMIT ? OFFSET ?",
                (limit, offset),
            ).fetchall()
            return [dict(r) for r in rows]

    def count(self) -> int:
        with self._lock:
            return int(self._conn.execute("SELECT COUNT(*) FROM alloc_records").fetchone()[0])

    def counts_by_kind(self) -> dict[str, int]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT result_kind, COUNT(*) c FROM alloc_records GROUP BY result_kind"
            ).fetchall()
            return {r["result_kind"]: int(r["c"]) for r in rows}

    def requested_size_summary(self) -> dict[str, int]:
        """前端/E2E 核对：各申请字节档位的记录数与总字节。"""
        with self._lock:
            total = int(self._conn.execute(
                "SELECT COALESCE(SUM(requested_bytes),0) FROM alloc_records").fetchone()[0])
            zero = int(self._conn.execute(
                "SELECT COUNT(*) FROM alloc_records WHERE requested_bytes=0").fetchone()[0])
            max_bytes = int(self._conn.execute(
                "SELECT COALESCE(MAX(requested_bytes),0) FROM alloc_records").fetchone()[0])
            return {"total_records": self.count(), "zero_records": zero,
                    "total_requested_bytes": total, "max_requested_bytes": max_bytes}

    def close(self) -> None:
        with self._lock:
            self._conn.close()
