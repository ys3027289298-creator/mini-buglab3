#!/usr/bin/env python3 -I
"""
按批汇总请求耗时表（定时任务入口）。

每次运行取 requests 表里 created_at 落在「上一批结束之后」的行，
按 created_at 的分钟批次归组，每批写一行到 request_stats。
重复运行不会重复统计；--force 清空历史并全量重算。

汇总口径只认 elapsed_ns 这一个 64 位整数：不读浮点、不做单位换算，
因此前端逐笔看到的数字与批次里的 min/max/P50/P99 来自同一份数据。
"""
import argparse
import json
import sqlite3
import sys
from datetime import datetime, timezone


def percentile(sorted_vals, q):
    if not sorted_vals:
        return None
    i = int(round(q * (len(sorted_vals) - 1)))
    return sorted_vals[max(0, min(i, len(sorted_vals) - 1))]


def aggregate(db_path, force=False):
    con = sqlite3.connect(db_path)
    con.row_factory = sqlite3.Row
    try:
        last_end = None
        if force:
            con.execute("DELETE FROM request_stats")
        else:
            row = con.execute(
                "SELECT MAX(batch_end) AS e FROM request_stats").fetchone()
            last_end = row["e"] if row and row["e"] else None

        sql = ("SELECT request_id, elapsed_ns, verdict, created_at, budget_ms "
               "FROM requests")
        args = []
        if last_end is not None:
            sql += " WHERE created_at > ?"
            args.append(last_end)
        sql += " ORDER BY created_at, request_id"
        rows = con.execute(sql, args).fetchall()

        batches = {}
        for r in rows:
            key = r["created_at"][:16]  # YYYY-MM-DD HH:MM
            b = batches.setdefault(key, {"start": r["created_at"],
                                         "end": r["created_at"],
                                         "vals": [], "exc": 0, "inv": 0})
            b["vals"].append(int(r["elapsed_ns"]))
            b["exc"] += 1 if r["verdict"] == "exceeded" else 0
            b["inv"] += 1 if r["verdict"] == "invalid" else 0
            b["end"] = max(b["end"], r["created_at"])

        written = []
        now = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M:%S")
        for key in sorted(batches):
            b = batches[key]
            vals = sorted(b["vals"])
            rec = {
                "batch_start": b["start"],
                "batch_end": b["end"],
                "n_requests": len(vals),
                "n_exceeded": b["exc"],
                "n_invalid": b["inv"],
                "elapsed_min_ns": vals[0],
                "elapsed_max_ns": vals[-1],
                "elapsed_p50_ns": percentile(vals, 0.50),
                "elapsed_p99_ns": percentile(vals, 0.99),
            }
            # 表上没有唯一键，显式查一次再写，保证 force 与增量两种模式
            # 叠加时不会写出重复批
            dup = con.execute(
                "SELECT 1 FROM request_stats WHERE batch_start=? AND batch_end=? "
                "AND n_requests=?",
                (rec["batch_start"], rec["batch_end"], rec["n_requests"])).fetchone()
            if dup:
                continue
            con.execute(
                "INSERT INTO request_stats(batch_start,batch_end,n_requests,"
                "n_exceeded,n_invalid,elapsed_min_ns,elapsed_max_ns,"
                "elapsed_p50_ns,elapsed_p99_ns,created_at) VALUES(?,?,?,?,?,?,?,?,?,?)",
                (rec["batch_start"], rec["batch_end"], rec["n_requests"],
                 rec["n_exceeded"], rec["n_invalid"], rec["elapsed_min_ns"],
                 rec["elapsed_max_ns"], rec["elapsed_p50_ns"],
                 rec["elapsed_p99_ns"], now))
            written.append(rec)
        con.commit()
        return written
    finally:
        con.close()


def main(argv=None):
    ap = argparse.ArgumentParser(description="按批汇总请求耗时表")
    ap.add_argument("--db", required=True, help="SQLite 路径")
    ap.add_argument("--force", action="store_true", help="按全部历史重新汇总")
    ap.add_argument("--json", action="store_true", help="只打印本次写入的批次")
    ns = ap.parse_args(argv)
    written = aggregate(ns.db, force=ns.force)
    if ns.json:
        print(json.dumps(written, ensure_ascii=False, indent=2))
    else:
        for r in written:
            print(f"batch {r['batch_start']} ~ {r['batch_end']}  "
                  f"n={r['n_requests']} exceeded={r['n_exceeded']} "
                  f"invalid={r['n_invalid']} "
                  f"p50={r['elapsed_p50_ns']}ns p99={r['elapsed_p99_ns']}ns")
        if not written:
            print("no new rows to aggregate")
    return 0


if __name__ == "__main__":
    sys.exit(main())
