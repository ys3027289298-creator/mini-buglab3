#!/usr/bin/env python3
"""汇总四份验收数据 + 静态层级扫描 + HTTP 端到端证据，生成 SUMMARY.md。

四份数据严格分开量（各自独立进程/文件）：
  01_mixed_change.json        混合变更走完检查
  02_lock_hierarchy.json      层级图成环检查（运行时 DFS）
  03_concurrent_wait.json     并发变更线程等待时长（限 200ms）
  04_single_change_latency.json 单次变更分位数（P99 限 40ms）
另：02_static_scan.json 源码契约扫描；http_e2e.json 前端/接口/库/日志端到端。
"""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MD = os.path.join(ROOT, "artifacts", "measure", "SUMMARY.md")
JS = os.path.join(ROOT, "artifacts", "measure", "summary.json")
D = os.path.join(ROOT, "artifacts", "measure")


def load(name):
    p = os.path.join(D, name)
    if not os.path.exists(p):
        return None
    with open(p, encoding="utf-8") as f:
        return json.load(f)


def main():
    m1 = load("01_mixed_change.json")
    m2 = load("02_lock_hierarchy.json")
    m3 = load("03_concurrent_wait.json")
    m4 = load("04_single_change_latency.json")
    static = load("02_static_scan.json")
    e2e = load("http_e2e.json")

    rows = []
    overall = True

    def row(item, criterion, value, ok):
        nonlocal overall
        overall = overall and ok
        rows.append({"item": item, "criterion": criterion, "value": value, "pass": ok})

    if m1:
        row("① 混合变更走完", "所有检查通过",
            f"{m1.get('checks_passed')}/{m1.get('checks_total')} 检查",
            bool(m1.get("all_pass")))
    else:
        row("① 混合变更走完", "数据文件存在", "缺失 01_mixed_change.json", False)

    if m2:
        edges = ", ".join(f"{e['from']}→{e['to']}×{e['count']}" for e in m2.get("edges", []))
        row("② 层级图成环检查", "acyclic=true（DFS 无环）",
            f"cycle_found={m2.get('cycle_found')}；边: {edges}",
            bool(m2.get("acyclic")) and not m2.get("cycle_found"))
    else:
        row("② 层级图成环检查", "数据文件存在", "缺失 02_lock_hierarchy.json", False)

    if static:
        row("②b 源码拆分契约扫描", "静态检查全部通过",
            f"{static.get('checks_passed')}/{static.get('checks_total')}",
            bool(static.get("all_pass")))
    else:
        row("②b 源码拆分契约扫描", "数据文件存在", "缺失 02_static_scan.json", False)

    if m3:
        w = m3.get("wait_all", {})
        row("③ 并发变更等待时长", "任意线程最大等待 ≤ 200 ms",
            f"max={w.get('max_ms', 0):.3f} ms  p99={w.get('p99_ms', 0):.3f} ms  "
            f"样本={w.get('samples')}  并发={m3.get('threads')}×{m3.get('iters_per_thread')}",
            bool(m3.get("pass")) and w.get("max_ms", 1e9) <= 200.0)
    else:
        row("③ 并发变更等待时长", "数据文件存在", "缺失 03_concurrent_wait.json", False)

    if m4:
        p = m4.get("percentiles_ms", {})
        row("④ 单次变更分位数", "P99 ≤ 40 ms",
            f"P50={p.get('p50', 0):.4f}  P95={p.get('p95', 0):.4f}  "
            f"P99={p.get('p99', 0):.4f}  max={p.get('max', 0):.3f} ms  n={m4.get('samples')}",
            bool(m4.get("pass")) and p.get("p99", 1e9) <= 40.0)
    else:
        row("④ 单次变更分位数", "数据文件存在", "缺失 04_single_change_latency.json", False)

    if e2e:
        row("附 前端/接口/DB/日志 E2E", "端到端检查全部通过",
            f"{e2e.get('checks_passed')}/{e2e.get('checks_total')} 检查",
            bool(e2e.get("all_pass")))

    with open(JS, "w", encoding="utf-8") as f:
        json.dump({"overall_pass": overall, "rows": rows}, f, ensure_ascii=False, indent=2)

    lines = ["# 锁层级重做 · 验收数据汇总", "",
             "方案：**拆内层**（不使用可重入锁）。内层 `cfg_change_apply_locked` / "
             "`nest_step_*_held` 不再加 net/store 锁，前提由外层按固定层级 "
             "`NET(1) → STORE(2) → LOG(3)` 加锁保证；函数名 `_held` 与头文件注释写明契约。", "",
             "| 验收项 | 阈值/判据 | 实测 | 结论 |", "|---|---|---|---|"]
    for r in rows:
        lines.append(f"| {r['item']} | {r['criterion']} | {r['value']} | "
                     f"{'✅ PASS' if r['pass'] else '❌ FAIL'} |")
    lines += ["", f"**总体结论：{'全部通过 ✅' if overall else '存在未达标项 ❌'}**", "",
              "原始数据（四份分开量）：",
              "- `01_mixed_change.json` — 混合变更走完检查",
              "- `02_lock_hierarchy.json` / `lock_hierarchy.dot` / `lock_hierarchy.txt` — 层级图与成环检查",
              "- `02_static_scan.json` — 源码拆分契约静态扫描",
              "- `03_concurrent_wait.json` / `03_wait_samples.csv` — 并发等待时长",
              "- `04_single_change_latency.json` / `04_latency_samples.csv` — 单次变更分位数",
              "- `http_e2e.json` — 前端按接口提交 + 数据库 + 变更日志端到端证据", ""]
    with open(MD, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))

    print("\n".join(f"[{'PASS' if r['pass'] else 'FAIL'}] {r['item']} :: {r['value']}" for r in rows))
    print(f"\nSUMMARY -> {os.path.relpath(MD, ROOT)}")
    print(f"OVERALL: {'PASS' if overall else 'FAIL'}")
    return 0 if overall else 1


if __name__ == "__main__":
    sys.exit(main())
