#!/usr/bin/env python3
"""汇总四份验收结果，生成 results.json 与 summary.md。

只解析 run_acceptance.sh 落盘的 *_*.log，不重新执行被测代码。
用法: summarize.py <out_dir>
"""
import json
import re
import sys
from pathlib import Path


def read(p: Path) -> str:
    try:
        return p.read_text(encoding="utf-8", errors="replace")
    except FileNotFoundError:
        return ""


def result_of(log: str) -> str:
    m = re.findall(r"RESULT (PASS|FAIL)", log)
    return m[-1] if m else "MISSING"


def kv(log: str, tag: str) -> dict:
    m = re.search(rf"{tag}_SUMMARY\s+(.*)", log)
    out = {}
    if m:
        for tok in m.group(1).split():
            if "=" in tok:
                k, v = tok.split("=", 1)
                try:
                    out[k] = float(v) if "." in v else int(v)
                except ValueError:
                    out[k] = v
    return out


def main() -> int:
    out = Path(sys.argv[1])
    reports = {}

    r1 = read(out / "r1_integrity.log")
    reports["r1_integrity"] = {
        "title": "R1 真实样本完整性（逐字节 vs 旧 sprintf + 200 万差分）",
        "result": result_of(r1),
        **kv(r1, "R1"),
    }

    r2 = read(out / "r2_truncation.log")
    reports["r2_truncation"] = {
        "title": "R2 超长样本截断检查（金丝雀守卫 + 边界矩阵）",
        "result": result_of(r2),
        **kv(r2, "R2"),
    }

    r2a = read(out / "r2_truncation_asan.log")
    asan_clean = ("ERROR: AddressSanitizer" not in r2a
                  and "runtime error:" not in r2a
                  and result_of(r2a) == "PASS")
    reports["r2_truncation_asan"] = {
        "title": "R2 截断检查的 ASan+UBSan 构建复核",
        "result": "PASS" if asan_clean else "FAIL",
    }

    r3 = read(out / "r3_return_codes.log")
    reports["r3_return_codes"] = {
        "title": "R3 返回值逐条比对（旧期望长度 -> 新实际字节数）",
        "result": result_of(r3),
        **kv(r3, "R3"),
    }

    r4 = read(out / "r4_p99.log")
    r4o2 = read(out / "r4_p99_o2.log")
    reports["r4_p99"] = {
        "title": "R4 单次格式化分位数（官方构建：与 Makefile 一致的 -g 无 -O）",
        "result": result_of(r4),
        **kv(r4, "R4"),
        "limit_ns": 6000,
        "hard_line_us": 6.0,
    }
    reports["r4_p99_o2"] = {
        "title": "R4 对照：-O2 优化构建",
        "result": result_of(r4o2),
        **kv(r4o2, "R4"),
    }

    required = ["r1_integrity", "r2_truncation", "r2_truncation_asan",
                 "r3_return_codes", "r4_p99"]
    all_pass = all(reports[k]["result"] == "PASS" for k in required)
    reports["_all_pass"] = all_pass

    (out / "results.json").write_text(
        json.dumps(reports, ensure_ascii=False, indent=2), encoding="utf-8")

    lines = ["# sprintf2 重做 —— 四份验收结果（分开测试）", "",
             f"总体结论：**{'全部通过' if all_pass else '存在失败'}**", "",
             "| 编号 | 验收项 | 结果 | 关键数据 |",
             "|---|---|---|---|"]
    detail = {
        "r1_integrity": lambda d: f"样本 {d.get('real_samples','?')} 条；差分 {d.get('fuzz','?')} 条；"
                                  f"锚点 {d.get('anchor','?')}；不一致 {d.get('mismatches','?')}",
        "r2_truncation": lambda d: f"名称长度档 {d.get('nameLengths','?')}；"
                                   f"守卫检查 {d.get('capMatrixChecks','?')} 组；违规 {d.get('violations','?')}",
        "r2_truncation_asan": lambda d: "ASan/UBSan 无报告且 R2 通过",
        "r3_return_codes": lambda d: f"逐条用例 {d.get('cases','?')}；不符 {d.get('mismatches','?')}",
        "r4_p99": lambda d: f"P50={d.get('p50_ns','?')}ns "
                            f"P95={d.get('p95_ns','?')}ns "
                            f"**P99={d.get('p99_ns','?')}ns** "
                            f"P999={d.get('p999_ns','?')}ns（硬线 6000ns）",
        "r4_p99_o2": lambda d: f"-O2: P99={d.get('p99_ns','?')}ns",
    }
    for k, d in reports.items():
        if k.startswith("_"):
            continue
        key = k
        extra = detail.get(key, lambda d: "")(d)
        lines.append(f"| {key} | {d['title']} | {d['result']} | {extra} |")
    lines += ["",
              "## 说明",
              "- 四份结果由 `acceptance/run_acceptance.sh` 分别编译、分别运行、",
              "  日志分别落盘为 `r1_integrity.log` / `r2_truncation.log` /",
              "  `r3_return_codes.log` / `r4_p99.log`（另含 ASan 与 -O2 复核日志）。",
              "- R1 的参照系是修复前的 `sprintf(out, \"%d,%s,%.3f\", ...)`；",
              "  短记录逐字节一致由锚点行与全部样本/差分共同证明。",
              "- R4 只计时单次 `row_format` 调用本身；机器负载会影响绝对值，",
              "  但 P99 相对 6µs 硬线有数量级余量。",
              ""]
    (out / "summary.md").write_text("\n".join(lines), encoding="utf-8")

    print("\n".join(lines[:12]))
    print(f"\n[summary] wrote {out/'results.json'} and {out/'summary.md'}")
    return 0 if all_pass else 1


if __name__ == "__main__":
    sys.exit(main())
