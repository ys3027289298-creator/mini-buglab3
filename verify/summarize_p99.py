#!/usr/bin/env python3
"""验收结果 3：单次读 P99 汇总与阈值判定（<= 25 ns）。

读取 read_p99 产出的一份或多份原始 JSON（不同编译档位），
按读路径(alive / postfree-null)汇总 5 轮的 P99，
以【所有轮次中最差的 P99】作为判定值（最保守）。

用法: summarize_p99.py <out.json> <out.txt> <label1>=<raw1.json>
                          [<label2>=<raw2.json> ...]
退出码：所有档位/路径 worst-P99 <= 25ns 为 0，否则 1。
"""
import json
import statistics
import sys
from datetime import datetime, timezone

THRESHOLD_NS = 25.0


def summarize_one(label, path):
    with open(path, "r", encoding="utf-8") as fh:
        data = json.load(fh)
    paths = {}
    for row in data["results"]:
        paths.setdefault(row["path"], []).append(row)
    out_paths = {}
    ok = True
    for pname, rows in paths.items():
        p99 = [r["p99_ns"] for r in rows]
        p50 = [r["p50_ns"] for r in rows]
        p999 = [r["p999_ns"] for r in rows]
        worst_p99 = max(p99)
        median_p99 = statistics.median(p99)
        path_ok = worst_p99 <= THRESHOLD_NS
        ok = ok and path_ok
        out_paths[pname] = {
            "rounds": len(rows),
            "samples_per_round": rows[0]["samples"],
            "p50_ns_median": round(statistics.median(p50), 3),
            "p99_ns_by_round": [round(x, 3) for x in p99],
            "p99_ns_median": round(median_p99, 3),
            "p99_ns_worst": round(worst_p99, 3),
            "p999_ns_worst": round(max(p999), 3),
            "threshold_ns": THRESHOLD_NS,
            "pass": path_ok,
            "per_round": [
                {k: r[k] for k in (
                    "round", "p50_cycles", "p99_cycles", "p999_cycles",
                    "max_cycles", "p50_ns", "p95_ns", "p99_ns",
                    "p999_ns", "max_ns")}
                for r in rows
            ],
        }
    return {
        "build_label": label,
        "raw_json": path,
        "tsc_hz_calibrated": data.get("tsc_hz_calibrated"),
        "threshold_ns": THRESHOLD_NS,
        "paths": out_paths,
        "pass": ok,
    }


def main(argv):
    if len(argv) < 4:
        print(__doc__, file=sys.stderr)
        return 2
    out_json, out_txt = argv[1], argv[2]
    specs = []
    for spec in argv[3:]:
        if "=" not in spec:
            print(f"bad spec (need label=path): {spec}", file=sys.stderr)
            return 2
        label, path = spec.split("=", 1)
        specs.append((label, path))

    builds = [summarize_one(label, path) for label, path in specs]
    # 官方判定以项目 Makefile 默认档位（-O0 -g，无优化）的 alive 读为准；
    # 若没有 O0 标签则取全部档位中最差值。
    official = None
    for b in builds:
        if "O0" in b["build_label"] or "o0" in b["build_label"]:
            official = b
            break
    if official is None:
        official = max(builds, key=lambda b: max(
            p["p99_ns_worst"] for p in b["paths"].values()))

    alive = official["paths"].get("alive")
    verdict_pass = all(b["pass"] for b in builds)
    report = {
        "result_id": "r3_read_p99",
        "title": "单次读 box_get 的 P99 延迟（含新增判空）",
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "threshold_ns": THRESHOLD_NS,
        "official_build": official["build_label"],
        "official_alive_p99_worst_ns": alive["p99_ns_worst"] if alive else None,
        "official_alive_p99_median_ns": alive["p99_ns_median"] if alive else None,
        "all_builds_pass": verdict_pass,
        "pass": bool(verdict_pass and alive and alive["pass"]),
        "method": "每样本 rdtsc 包住恰好一次 box_get（lfence 定序），"
                  "TSC 频率运行时校准，qsort 最近秩百分位，5 轮取最差 P99；"
                  "测得区间含计时开销，为单次读延迟的保守上界。",
        "builds": builds,
    }
    with open(out_json, "w", encoding="utf-8") as fh:
        json.dump(report, fh, ensure_ascii=False, indent=2)
        fh.write("\n")

    L = []
    L.append("=" * 78)
    L.append("结果 3 / R3：单次读 P99（重做后的 box_get，含释放置空+读前判空）")
    L.append("=" * 78)
    L.append(report["method"])
    L.append(f"阈值: P99 <= {THRESHOLD_NS:.0f} ns")
    L.append("")
    for b in builds:
        L.append(f"--- 编译档位: {b['build_label']}  "
                 f"(TSC={b['tsc_hz_calibrated']:.0f} Hz)  "
                 f"总体={'PASS' if b['pass'] else 'FAIL'}")
        for pname, p in b["paths"].items():
            L.append(
                f"  路径 {pname:14s} 轮数={p['rounds']} "
                f"样本/轮={p['samples_per_round']}")
            L.append(
                f"    P50中位={p['p50_ns_median']:6.3f} ns  "
                f"P99各轮={p['p99_ns_by_round']}")
            L.append(
                f"    P99中位={p['p99_ns_median']:6.3f} ns  "
                f"P99最差={p['p99_ns_worst']:6.3f} ns  "
                f"P999最差={p['p999_ns_worst']:8.3f} ns  "
                f"[阈值 {THRESHOLD_NS:.0f}ns] -> "
                f"{'PASS' if p['pass'] else 'FAIL'}")
    L.append("")
    L.append(f"官方判定档位: {report['official_build']}")
    L.append(f"官方 alive 单次读 P99（5 轮最差）= "
             f"{report['official_alive_p99_worst_ns']} ns "
             f"<= {THRESHOLD_NS:.0f} ns ? "
             f"{'YES' if report['pass'] else 'NO'}")
    L.append("总体结论: " + ("PASS —— 单次读 P99 满足 25ns 预算"
                            if report["pass"]
                            else "FAIL —— P99 超预算"))
    L.append("=" * 78)
    text = "\n".join(L) + "\n"
    with open(out_txt, "w", encoding="utf-8") as fh:
        fh.write(text)
    print(text)
    return 0 if report["pass"] else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
