#!/usr/bin/env python3
"""每小时采样一次描述符数，写入运维表。

数据源（按优先级）：
  1. 运行中的进程通过 /api/fd 暴露 fdlife_live()（存活句柄数）。
  2. 采不到 HTTP 时，调用 fd_opsd --snapshot 取同一份指标。
  3. 再兜底读当前进程自身的 /proc/self/fd，标注 source。
同一整点只写一行（ts_hour 为主键，重复采样以最后一次为准），行数即小时数。

表结构 fd_ops(ts_hour TEXT PK, ts TEXT, live_fds INTEGER, capacity INTEGER,
               open_failures INTEGER, source TEXT)
"""
import argparse
import json
import os
import sqlite3
import subprocess
import sys
import urllib.request
from datetime import datetime, timezone

DDL = """
CREATE TABLE IF NOT EXISTS fd_ops (
    ts_hour        TEXT PRIMARY KEY,   -- 'YYYY-MM-DDTHH:00Z'，每小时一行
    ts             TEXT NOT NULL,      -- 实际采样时刻
    live_fds       INTEGER NOT NULL,   -- 存活句柄/描述符数
    capacity       INTEGER,            -- 硬上限
    open_failures  INTEGER,            -- 累计打开失败（本小时快照）
    source         TEXT NOT NULL       -- api | snapshot | proc
);
"""


def ensure(conn):
    conn.executescript(DDL)
    conn.commit()


def hour_key(ts: datetime) -> str:
    return ts.astimezone(timezone.utc).strftime("%Y-%m-%dT%H:00Z")


def read_api(url: str) -> dict:
    with urllib.request.urlopen(url, timeout=2) as r:
        data = json.loads(r.read().decode("utf-8"))
    return {
        "live_fds": int(data["live"]),
        "capacity": int(data["capacity"]),
        "open_failures": int(data.get("open_failures", 0)),
        "source": "api",
    }


def read_snapshot(bin_path: str) -> dict:
    out = subprocess.run([bin_path, "--snapshot"], capture_output=True,
                         text=True, timeout=5, check=True).stdout
    data = json.loads(out)
    return {
        "live_fds": int(data["live"]),
        "capacity": int(data["capacity"]),
        "open_failures": int(data.get("open_failures", 0)),
        "source": "snapshot",
    }


def read_proc() -> dict:
    try:
        n = len([e for e in os.listdir("/proc/self/fd") if not e.startswith(".")])
    except OSError:
        n = -1
    return {"live_fds": n, "capacity": None, "open_failures": None, "source": "proc"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--db", required=True)
    ap.add_argument("--api", default="http://127.0.0.1:8099/api/fd")
    ap.add_argument("--snapshot-bin", default=None,
                    help="fd_opsd 路径，HTTP 不可达时用 --snapshot 兜底")
    ap.add_argument("--now", default=None, help="ISO 时间，测试用")
    args = ap.parse_args()

    ts = datetime.fromisoformat(args.now) if args.now else datetime.now(timezone.utc)
    if ts.tzinfo is None:
        ts = ts.replace(tzinfo=timezone.utc)

    try:
        sample = read_api(args.api)
    except Exception:
        sample = None
    if sample is None and args.snapshot_bin:
        try:
            sample = read_snapshot(args.snapshot_bin)
        except Exception:
            sample = None
    if sample is None:
        sample = read_proc()

    conn = sqlite3.connect(args.db)
    ensure(conn)
    # 同一整点重复采样：以最后一次为准，仍是一小时一行
    conn.execute(
        "INSERT INTO fd_ops(ts_hour, ts, live_fds, capacity, open_failures, source) "
        "VALUES(?,?,?,?,?,?) "
        "ON CONFLICT(ts_hour) DO UPDATE SET "
        "ts=excluded.ts, live_fds=excluded.live_fds, capacity=excluded.capacity, "
        "open_failures=excluded.open_failures, source=excluded.source",
        (hour_key(ts), ts.isoformat(), sample["live_fds"], sample["capacity"],
         sample["open_failures"], sample["source"]),
    )
    conn.commit()
    rows = conn.execute("SELECT COUNT(*) FROM fd_ops").fetchone()[0]
    print(json.dumps({"inserted_hour": hour_key(ts), "rows": rows, **sample}))
    conn.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
