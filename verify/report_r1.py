#!/usr/bin/env python3
"""验收结果 1：释放后读的返回检查（高频 + 低频一致）。

汇总 check_postfree 的 fixed/ref 各两次运行、fixed 的 ASan 运行、
仓库自带 test_dangling 在 plain/asan/tsan 下的结果，生成
artifacts/r1_postfree.json 与 r1_postfree.txt。

判定（只认重做后的 fixed 实现）：
  - fixed HF 与 LF 两次运行退出码 0，summary.contract_pass=true；
  - 每个 box：alive_mismatches=0、postfree_nonnull=0、
    immediate_postfree_null=true；LF 额外 delayed_postfree_null=true；
  - fixed 的 ASan/UBSan 运行退出 0 且日志无 sanitizer 诊断；
  - 仓库 tests/test_dangling 在 plain/asan/tsan 下输出 "dangling: OK"
    且无 sanitizer 诊断。
ref（HEAD 原始缺陷实现）的结果只作为“修复前确实能读到旧指针/旧残留”
的对照证据，不参与 PASS 判定。

用法: report_r1.py --raw DIR --status step_status.tsv
                  --out-json r1_postfree.json --out-txt r1_postfree.txt
"""
import argparse
import json
import os
import sys
from datetime import datetime, timezone

SAN_MARKERS = ("ERROR: AddressSanitizer", "ERROR: ThreadSanitizer",
               "runtime error:", "SUMMARY: AddressSanitizer",
               "WARNING: ThreadSanitizer", "FATAL: ThreadSanitizer",
               "unexpected memory mapping", "ThreadSanitizer:")


def load_json(path):
    try:
        with open(path, "r", encoding="utf-8") as fh:
            return json.load(fh)
    except (OSError, json.JSONDecodeError):
        return None


def load_status(path):
    st = {}
    try:
        with open(path, "r", encoding="utf-8") as fh:
            for line in fh:
                parts = line.rstrip("\n").split("\t")
                if len(parts) >= 2:
                    st[parts[0]] = int(parts[1])
    except OSError:
        pass
    return st


def read_log(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            return fh.read()
    except OSError:
        return ""


def sanitizer_clean(text):
    return not any(m in text for m in SAN_MARKERS)


def box_contract_ok(box, mode):
    if not box:
        return False, "summary 缺 box"
    problems = []
    if not box.get("set_ok"):
        problems.append("set 失败")
    if box.get("alive_mismatches", 1) != 0:
        problems.append(
            f"存活内容不一致 {box.get('alive_mismatches')} 次")
    if box.get("postfree_nonnull", 1) != 0:
        problems.append(
            f"释放后读到非 NULL {box.get('postfree_nonnull')} 次")
    if not box.get("immediate_postfree_null"):
        problems.append("释放后立即读未返回 NULL")
    if mode == "lf" and not box.get("delayed_postfree_null"):
        problems.append("隔 3 秒延迟读未返回 NULL")
    return (len(problems) == 0), "; ".join(problems) or "全部返回检查通过"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--raw", required=True)
    ap.add_argument("--status", required=True)
    ap.add_argument("--out-json", required=True)
    ap.add_argument("--out-txt", required=True)
    args = ap.parse_args()
    raw = args.raw
    status = load_status(args.status)
    checks = []

    def add(name, ok, detail=""):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})

    fixed_runs = {}
    for mode, fname in (("hf", "r1_fixed_hf.json"),
                        ("lf", "r1_fixed_lf.json")):
        summ = load_json(os.path.join(raw, fname))
        rc = status.get(f"r1_fixed_{mode}")
        run_ok = rc == 0 and summ is not None and summ.get("contract_pass")
        box_details = []
        if summ:
            for b in summ.get("boxes", []):
                ok, detail = box_contract_ok(b, mode)
                box_details.append({
                    "box": b.get("box"), "ok": ok, "detail": detail,
                    "alive_reads": b.get("alive_reads"),
                    "alive_matches": b.get("alive_matches"),
                    "postfree_reads": b.get("postfree_reads"),
                    "postfree_null": b.get("postfree_null"),
                    "postfree_nonnull": b.get("postfree_nonnull"),
                    "immediate_null": b.get("immediate_postfree_null"),
                    "delayed_null": b.get("delayed_postfree_null"),
                    "delayed_wait_ns": b.get("delayed_wait_ns"),
                })
                run_ok = run_ok and ok
        fixed_runs[mode] = {
            "exit_code": rc, "summary": summ, "boxes": box_details,
            "pass": bool(run_ok),
        }
        add(f"fixed {mode.upper()} 驱动：释放后读全部返回 NULL 且"
            f"存活内容一致（退出码 {rc}）", run_ok,
            "; ".join(f"{d['box']}:{d['detail']}" for d in box_details)
            or "无 summary")

    # fixed 的 ASan/UBSan 驱动运行，以及 TSan 驱动运行（TSan 需 setarch -R
    # 关闭 ASLR，规避 WSL2 新内核上的 "unexpected memory mapping" 运行时问题）
    san_runs = {}
    san_specs = [
        ("r1_fixed_asan_hf", "ASan+UBSan"),
        ("r1_fixed_asan_lf", "ASan+UBSan"),
        ("r1_fixed_tsan_hf", "TSan"),
        ("r1_fixed_tsan_lf", "TSan"),
    ]
    for name, label in san_specs:
        log = read_log(os.path.join(raw, name + ".log"))
        rc = status.get(name)
        clean = sanitizer_clean(log)
        ok = rc == 0 and clean
        san_runs[name] = {"exit_code": rc, "sanitizer_clean": clean,
                          "tool": label, "pass": ok}
        add(f"重做容器 {name} 在 {label} 下干净退出（rc={rc}）",
            ok, "未发现 sanitizer 诊断" if clean else
            "日志含 sanitizer/运行时诊断:\n" +
            "\n".join(l for l in log.splitlines()
                      if any(m in l for m in SAN_MARKERS))[:500])

    # 仓库自带测试三种模式
    proj = {}
    for mode, logname, step in (
            ("plain", "project_dangling_plain.log", "project_dangling_plain"),
            ("asan", "project_dangling_asan.log", "project_dangling_asan"),
            ("tsan", "project_dangling_tsan.log", "project_dangling_tsan")):
        log = read_log(os.path.join(raw, logname))
        ok_marker = "dangling: OK" in log
        clean = sanitizer_clean(log)
        rc = status.get(step)
        ok = ok_marker and clean and (rc == 0 if rc is not None else ok_marker)
        proj[mode] = {"exit_code": rc, "ok_marker": ok_marker,
                      "sanitizer_clean": clean, "pass": ok}
        add(f"仓库 tests/test_dangling {mode} 模式通过且无内存诊断", ok,
            f"rc={rc}, 'dangling: OK'={ok_marker}, clean={clean}")

    # ---- 对照证据：HEAD 原始缺陷实现 ----
    ref_evidence = {}
    for mode, fname in (("hf", "r1_ref_hf.json"),
                        ("lf", "r1_ref_lf.json")):
        summ = load_json(os.path.join(raw, fname))
        rc = status.get(f"r1_ref_{mode}")
        boxes = []
        defect_seen = False
        needle_delayed = False
        if summ:
            for b in summ.get("boxes", []):
                nonnull = b.get("postfree_nonnull", 0)
                if nonnull > 0:
                    defect_seen = True
                if b.get("ref_needle_found_delayed"):
                    needle_delayed = True
                boxes.append({
                    "box": b.get("box"),
                    "postfree_nonnull": nonnull,
                    "postfree_null": b.get("postfree_null"),
                    "dangling_ptr": b.get("ref_dangling_ptr"),
                    "first_bytes_hex": b.get("ref_first_bytes_hex"),
                    "needle_found_immediate":
                        b.get("ref_needle_found_immediate"),
                    "needle_found_delayed":
                        b.get("ref_needle_found_delayed"),
                })
        ref_evidence[mode] = {
            "exit_code": rc,
            "summary_contract_pass": summ.get("contract_pass") if summ else None,
            "dangling_read_observed": defect_seen,
            "marker_tail_survives_3s_delay": needle_delayed,
            "boxes": boxes,
        }
        add(f"[对照] HEAD 原始实现 {mode.upper()}：释放后仍返回悬垂指针"
            f"（rc={rc}，契约失败={not (summ and summ.get('contract_pass'))}）",
            defect_seen or (rc == 3),
            "原始实现如预期暴露缺陷：box_free 不置空、box_get 不判空")

    ref_asan_log = read_log(os.path.join(raw, "ref_orig_asan.log"))
    ref_asan_uaf = "heap-use-after-free" in ref_asan_log
    ref_asan_rc = status.get("ref_orig_asan")
    add("[对照] HEAD 原始 test_dangling 在 ASan 下报告 heap-use-after-free",
        ref_asan_uaf,
        f"rc={ref_asan_rc}；" +
        ("已捕获 UAF 报告" if ref_asan_uaf else "未捕获 UAF 报告"))

    ref_plain_log = read_log(os.path.join(raw, "ref_orig_plain.log"))
    ref_plain_shows = "after free" in ref_plain_log
    add("[对照] HEAD 原始 test_dangling plain 运行存在释放后读输出",
        ref_plain_shows,
        "原始测试在 free 后继续 printf box_get 结果（悬垂读）")

    overall = all(c["ok"] for c in checks
                  if not c["name"].startswith("[对照]"))
    # 对照项本身的“证据采集成功”也应成立，但不影响修复验收结论
    evidence_ok = all(c["ok"] for c in checks
                      if c["name"].startswith("[对照]"))

    report = {
        "result_id": "r1_postfree",
        "title": "验收一：释放后读的返回检查（HF/LF 驱动一致）",
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "pass": bool(overall),
        "evidence_collection_pass": bool(evidence_ok),
        "fixed_runs": fixed_runs,
        "fixed_sanitizer_runs": san_runs,
        "shipped_test_modes": proj,
        "baseline_ref_evidence": ref_evidence,
        "baseline_ref_asan_uaf_detected": ref_asan_uaf,
        "checks": checks,
        "acceptance_statement": (
            "重做后的 strbox_t：box_free 释放后必置 NULL；box_get 读前必判空；"
            "高频 20 万次/箱 与低频（含释放后静默 3 秒再读）两种驱动下，"
            "所有释放后读均返回 NULL，未释放时内容逐字节正确；"
            "ASan/UBSan/TSan 无诊断。"),
    }
    with open(args.out_json, "w", encoding="utf-8") as fh:
        json.dump(report, fh, ensure_ascii=False, indent=2)
        fh.write("\n")

    L = ["=" * 78,
         "结果 1 / R1：释放后读的返回检查（高频 HF + 低频 LF，分开驱动）",
         "=" * 78,
         report["acceptance_statement"],
         ""]
    for mode in ("hf", "lf"):
        r = fixed_runs[mode]
        L.append(f"--- fixed {mode.upper()}（判定对象）rc={r['exit_code']} "
                 f"pass={r['pass']}")
        for d in r["boxes"]:
            L.append(f"    {d['box']:<12} {d['detail']} | "
                     f"alive {d['alive_matches']}/{d['alive_reads']} 匹配; "
                     f"postfree null={d['postfree_null']} "
                     f"nonnull={d['postfree_nonnull']}; "
                     f"immediate_null={d['immediate_null']}"
                     + (f"; delayed_null={d['delayed_null']} "
                        f"wait={d['delayed_wait_ns'] / 1e9:.2f}s"
                        if mode == "lf" else ""))
    L.append("")
    L.append("---  sanitizer / 仓库自带测试")
    for name, r in san_runs.items():
        L.append(f"    {name}: rc={r['exit_code']} clean={r['sanitizer_clean']}")
    for mode, r in proj.items():
        L.append(f"    test_dangling[{mode}]: rc={r['exit_code']} "
                 f"OK_marker={r['ok_marker']} clean={r['sanitizer_clean']}")
    L.append("")
    L.append("---  对照证据：HEAD 原始缺陷实现（不参与 PASS 判定）")
    for mode in ("hf", "lf"):
        e = ref_evidence[mode]
        L.append(f"    ref {mode.upper()}: rc={e['exit_code']} "
                 f"dangling_read={e['dangling_read_observed']} "
                 f"marker_tail_after_3s={e['marker_tail_survives_3s_delay']}")
        for b in e["boxes"]:
            if b["postfree_nonnull"]:
                L.append(f"        {b['box']}: postfree_nonnull="
                         f"{b['postfree_nonnull']} ptr={b['dangling_ptr']} "
                         f"hex={b['first_bytes_hex']} "
                         f"needle_delayed={b['needle_found_delayed']}")
    L.append(f"    ref 原始 test 在 ASan 下 heap-use-after-free 捕获: "
             f"{ref_asan_uaf}")
    L.append("")
    for c in checks:
        tag = "PASS" if c["ok"] else "FAIL"
        L.append(f"  [{tag}] {c['name']}"
                 + (f" —— {c['detail'][:160]}" if c["detail"] else ""))
    L.append("")
    L.append("总体结论: " + ("PASS —— 释放后读检查全部满足，HF/LF 行为一致"
                            if overall else
                            "FAIL —— 存在未通过的释放后读检查"))
    L.append("=" * 78)
    text = "\n".join(L) + "\n"
    with open(args.out_txt, "w", encoding="utf-8") as fh:
        fh.write(text)
    print(text)
    return 0 if overall else 1


if __name__ == "__main__":
    sys.exit(main())
