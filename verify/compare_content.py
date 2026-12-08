#!/usr/bin/env python3
"""验收结果 2：未释放时的内容比对。

读取 content_match 探针分别链接【重做后容器】与【HEAD 原始缺陷容器】
产出的两份 JSON，逐用例逐字节比对 content_hex，要求完全一致。

用法: compare_content.py <fixed.json> <ref.json> <out.json> <out.txt>
退出码：全部一致为 0，否则 1。
"""
import json
import sys
from datetime import datetime, timezone


def load(path):
    with open(path, "r", encoding="utf-8") as fh:
        return json.load(fh)


def main(argv):
    if len(argv) != 5:
        print(__doc__, file=sys.stderr)
        return 2
    fixed_path, ref_path, out_json, out_txt = argv[1:5]
    fx = load(fixed_path)
    rf = load(ref_path)

    fc = {c["idx"]: c for c in fx["cases"]}
    rc = {c["idx"]: c for c in rf["cases"]}
    idxs = sorted(fc)

    checks = []
    all_ok = True
    for idx in idxs:
        a = fc[idx]
        b = rc.get(idx)
        if b is None:
            checks.append({
                "idx": idx, "ok": False,
                "reason": "ref 输出缺少该用例",
            })
            all_ok = False
            continue
        length_match = a["len"] == b["len"]
        bytes_identical = a["content_hex"] == b["content_hex"]
        self_check = bool(a.get("self_exact") and b.get("self_exact"))
        ok = length_match and bytes_identical and self_check
        all_ok = all_ok and ok
        checks.append({
            "idx": idx,
            "len": a["len"],
            "length_match": length_match,
            "bytes_identical": bytes_identical,
            "probe_self_check": self_check,
            "ok": ok,
        })

    report = {
        "result_id": "r2_content",
        "title": "未释放时读到的内容与重做前完全一致（逐字节比对）",
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "fixed_probe": fixed_path,
        "ref_probe": ref_path,
        "case_count": len(checks),
        "all_cases_identical": all_ok,
        "fixed_probe_self_check": bool(fx.get("self_check_pass")),
        "ref_probe_self_check": bool(rf.get("self_check_pass")),
        "pass": bool(all_ok and fx.get("self_check_pass")
                     and rf.get("self_check_pass")),
        "threshold": "内容必须与 HEAD 原始实现逐字节相同（无长度/字符差异）",
        "checks": checks,
    }
    with open(out_json, "w", encoding="utf-8") as fh:
        json.dump(report, fh, ensure_ascii=False, indent=2)
        fh.write("\n")

    lines = []
    lines.append("=" * 72)
    lines.append("结果 2 / R2：未释放时内容比对（fixed 重做后 vs HEAD 原始）")
    lines.append("=" * 72)
    lines.append(f"fixed 探针: {fixed_path}")
    lines.append(f"ref   探针: {ref_path}")
    lines.append(f"用例数: {len(checks)}（含空串/hello/长 marker/UTF-8/"
                 f"长度阶梯 1..65536/确定性图案）")
    lines.append("")
    lines.append(f"{'idx':>3} {'len':>6} {'长度一致':>8} {'字节一致':>8} "
                 f"{'探针自检':>8}  结论")
    for c in checks:
        if "reason" in c:
            lines.append(f"{c['idx']:>3}   --  {c['reason']}")
            continue
        lines.append(
            f"{c['idx']:>3} {c['len']:>6} "
            f"{('是' if c['length_match'] else '否'):>8} "
            f"{('是' if c['bytes_identical'] else '否'):>8} "
            f"{('是' if c['probe_self_check'] else '否'):>8}  "
            f"{'MATCH' if c['ok'] else 'DIFF'}")
    lines.append("")
    lines.append(f"探针自检 fixed={fx.get('self_check_pass')} "
                 f"ref={rf.get('self_check_pass')}")
    lines.append("总体结论: " + ("PASS —— 未释放时读到的内容与现在完全一致"
                                if report["pass"]
                                else "FAIL —— 存在内容差异"))
    lines.append("=" * 72)
    text = "\n".join(lines) + "\n"
    with open(out_txt, "w", encoding="utf-8") as fh:
        fh.write(text)
    print(text)
    return 0 if report["pass"] else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
